#pragma once
#include <HalStorage.h>

#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "SpillIndex.h"

class ZipFile {
 public:
  class SizeIndex {
    friend class ZipFile;
    struct Entry {
      uint32_t hash;
      uint32_t offset;
      bool uniqueHash = false;
    };
    static constexpr size_t SLAB_SIZE = 256;
    static constexpr size_t MAX_SLABS = 28;
    static constexpr size_t MAX_BYTES = 42 * 1024;
    std::unique_ptr<uint8_t[]> slabs[MAX_SLABS];
    std::string spillPaths[2];
    std::unique_lock<std::mutex> spillLock;
    std::unique_ptr<SpillIndex> spill;
    const std::string* scratchDirectory = nullptr;
    uint32_t directoryStart = 0;
    // Each record stores a 24-bit hash and a 24-bit directory-relative offset.
    size_t count = 0;
    bool ready = false;
    bool disabled = false;
    uint32_t hashAt(size_t i) const {
      const auto* p = slabs[i / SLAB_SIZE].get() + (i % SLAB_SIZE) * 6;
      uint32_t hash = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
      hash |= static_cast<uint32_t>(p[2]) << 16;
      return hash;
    }
    Entry at(size_t i) const {
      const auto* p = slabs[i / SLAB_SIZE].get() + (i % SLAB_SIZE) * 6;
      const uint32_t offset =
          static_cast<uint32_t>(p[3]) | (static_cast<uint32_t>(p[4]) << 8) | (static_cast<uint32_t>(p[5]) << 16);
      return {hashAt(i), directoryStart + offset};
    }
    void set(size_t i, Entry entry) {
      auto* p = slabs[i / SLAB_SIZE].get() + (i % SLAB_SIZE) * 6;
      const uint32_t offset = entry.offset - directoryStart;
      p[0] = static_cast<uint8_t>(entry.hash);
      p[1] = static_cast<uint8_t>(entry.hash >> 8);
      p[2] = static_cast<uint8_t>(entry.hash >> 16);
      for (unsigned j = 0; j < 3; ++j) p[3 + j] = static_cast<uint8_t>(offset >> (8 * j));
    }
    void swap(size_t a, size_t b) {
      auto* left = slabs[a / SLAB_SIZE].get() + (a % SLAB_SIZE) * 6;
      auto* right = slabs[b / SLAB_SIZE].get() + (b % SLAB_SIZE) * 6;
      for (unsigned j = 0; j < 6; ++j) std::swap(left[j], right[j]);
    }
    bool get(size_t i, Entry& entry, size_t probeNode = SIZE_MAX) const {
      if (!spill) {
        entry = at(i);
        return true;
      }
      SpillIndex::Record record{};
      bool unique = false;
      if (!spill->read(i, record, probeNode, &unique)) return false;
      entry = {record.hash, record.offset, unique};
      return true;
    }
    bool getHash(size_t i, uint32_t& hash, size_t probeNode = SIZE_MAX) const {
      if (!spill) {
        hash = hashAt(i);
        return true;
      }
      Entry entry{};
      if (!get(i, entry, probeNode)) return false;
      hash = entry.hash;
      return true;
    }
  };
  struct FileStatSlim {
    uint16_t method;             // Compression method
    uint32_t compressedSize;     // Compressed size
    uint32_t uncompressedSize;   // Uncompressed size
    uint32_t localHeaderOffset;  // Offset of local file header
  };

  struct ZipDetails {
    uint32_t centralDirOffset;
    uint32_t centralDirSize;
    uint16_t totalEntries;
    bool isSet;
  };

  static uint64_t fnvHash64(const char* s, size_t len) {
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < len; ++i) {
      hash ^= static_cast<uint8_t>(s[i]);
      hash *= 1099511628211ull;
    }
    return hash;
  }

 private:
  const std::string& filePath;
  HalFile file;
  ZipDetails zipDetails = {0, 0, 0, false};

  // Cursor for sequential central-dir scanning optimization
  uint32_t lastCentralDirPos = 0;
  bool lastCentralDirPosValid = false;
  // Reuse the lookup when extraction follows a size query for the same entry
  // while the archive stays open
  std::string lastLookupName;
  FileStatSlim lastLookup = {};
  bool lastLookupValid = false;
  SizeIndex* sizeIndex = nullptr;

  bool loadFileStatSlim(const char* filename, FileStatSlim* fileStat);
  bool readStatToStream(const FileStatSlim& stat, Print& output, size_t chunkSize, bool allowEarlyStop,
                        bool requireExactCompressedBytes = false, void (*yield)(void*) = nullptr,
                        void* yieldContext = nullptr);
  long getDataOffset(const FileStatSlim& fileStat);
  bool loadZipDetails();
  bool scanFileEntries(void* context, void (*visit)(void*, std::string_view, uint32_t, uint32_t));
  bool buildSizeIndex(bool& unavailable);
  void disableSizeIndex();
  bool loadIndexedSize(const char* filename, FileStatSlim* fileStat, bool& unavailable);
  bool readIndexedHeader(uint32_t offset, uint16_t& nameLength, uint32_t& next, FileStatSlim& stat);
  bool compareIndexedNames(uint32_t left, uint32_t right, int& order);
  bool compareIndexedName(uint32_t offset, const char* name, size_t length, int& order, FileStatSlim* statOut = nullptr,
                          uint32_t* nextOut = nullptr);

 public:
  explicit ZipFile(const std::string& filePath) : filePath(filePath) {}
  ~ZipFile() = default;
  // Zip file can be opened and closed by hand in order to allow for quick calculation of inflated file size
  // It is NOT recommended to pre-open it for any kind of inflation due to memory constraints
  bool isOpen() const { return !!file; }
  bool open();
  bool close();
  // Preserve fresh-open lookup order when an archive contains duplicate names.
  void restartMemberSearch() {
    lastCentralDirPosValid = false;
    lastLookupValid = false;
  }
  bool getInflatedFileSize(const char* filename, size_t* size);
  // The index and scratchDirectory must outlive this ZipFile's use of them.
  void enableSizeIndex(SizeIndex& index, const std::string& scratchDirectory) {
    index.scratchDirectory = &scratchDirectory;
    sizeIndex = &index;
  }
  // At most 32 normalized exact ZIP member names, with no archive-sized index.
  static constexpr size_t MAX_PROBE_MEMBERS = 32;
  enum class MemberState : uint8_t { Missing, Found, Ambiguous };
  enum class ProbeStatus : uint8_t { Complete, InvalidRequest, Unavailable };
  struct MemberResult {
    MemberState state = MemberState::Missing;
    uint64_t uncompressedSize = 0;
    uint32_t crc32 = 0;
    uint64_t centralOffset = 0;
    uint64_t centralStart = 0;
    uint64_t centralEnd = 0;
    uint64_t localOffset = 0;
    uint64_t compressedSize = 0;
    uint16_t flags = 0;
    uint16_t method = 0;
  };
  // Results change only after the directory bounds/count, all names, matched
  // metadata and close are checked. Unrelated extra payloads are skipped.
  // Found reports central-directory metadata, not verified content bytes.
  // No archive I/O or result pointers are needed when count is zero.
  ProbeStatus probeMembers(const std::string_view* names, size_t count, MemberResult* results,
                           void (*yield)(void*) = nullptr, void* yieldContext = nullptr);
  // The callback must stage all effects until this call returns Complete. The
  // archive and storage lock remain owned across the scan and each read; the
  // session must never escape the callback. The yield callback may service
  // the watchdog but must not mutate storage or re-enter this session. Offsets
  // in results cannot authorize a later extraction.
  static constexpr size_t MAX_PROBED_OUTPUT_BYTES = 2 * 1024 * 1024;
  static constexpr size_t MAX_PROBED_INPUT_BYTES = 4 * 1024 * 1024;
  static constexpr size_t MAX_PROBED_CHUNK_BYTES = 4096;
  class MemberSession {
   public:
    size_t count() const { return count_; }
    const MemberResult* result(size_t index) const { return index < count_ ? results_ + index : nullptr; }
    bool read(size_t index, Print& output, size_t chunkSize = 4096);
   private:
    friend class ZipFile;
    MemberSession(ZipFile& zip, const std::string_view* names, const MemberResult* results, size_t count,
                  void (*yield)(void*), void* yieldContext)
        : zip_(zip), names_(names), results_(results), count_(count), yield_(yield), yieldContext_(yieldContext) {}
    ZipFile& zip_;
    const std::string_view* names_;
    const MemberResult* results_;
    size_t count_;
    void (*yield_)(void*) = nullptr;
    void* yieldContext_ = nullptr;
    uint64_t bytesRead_ = 0;
    uint64_t compressedBytesRead_ = 0;
    bool healthy_ = true;
  };
  ProbeStatus withProbedMembers(const std::string_view* names, size_t count,
                                bool (*visit)(void*, MemberSession&), void* context,
                                void (*yield)(void*) = nullptr, void* yieldContext = nullptr);
 private:
  bool readProbedMember(std::string_view name, const MemberResult& result, Print& output, size_t chunkSize,
                        void (*yield)(void*), void* yieldContext);

 public:
  // Checked central-directory identity for a unique entry. Used to avoid
  // applying saved positions to a different chapter after book replacement.
  bool getContentIdentity(const char* filename, uint32_t& crc, uint32_t& size, void (*yield)(void*) = nullptr,
                          void* yieldContext = nullptr);
  // Due to the memory required to run each of these, it is recommended to not preopen the zip file for multiple
  // These functions will open and close the zip as needed
  uint8_t* readFileToMemory(const char* filename, size_t* size = nullptr, bool trailingNullByte = false);
  // allowEarlyStop: a short write from `out` is treated as the sink asking to
  // stop (returns true) instead of a write failure — used by header probes
  // that only need the first bytes of an entry.
  bool readFileToStream(const char* filename, Print& out, size_t chunkSize, bool allowEarlyStop = false);

  template <typename F>
  bool enumerateFilePaths(F&& callback) {
    return enumerateFileEntries([&callback](std::string_view path, uint32_t, uint32_t) { callback(path); });
  }

  // The path is valid only during the callback. False indicates an incomplete scan.
  template <typename F>
  bool enumerateFileEntries(F&& callback) {
    auto visit = [&callback](std::string_view path, uint32_t crc, uint32_t size) { callback(path, crc, size); };
    return scanFileEntries(&visit, [](void* context, std::string_view path, uint32_t crc, uint32_t size) {
      (*static_cast<decltype(visit)*>(context))(path, crc, size);
    });
  }
};
