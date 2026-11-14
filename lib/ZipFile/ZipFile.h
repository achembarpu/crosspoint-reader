#pragma once
#include <HalStorage.h>

#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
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
  std::unordered_map<std::string, FileStatSlim> fileStatSlimCache;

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
  long getDataOffset(const FileStatSlim& fileStat);
  bool loadZipDetails();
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
  bool loadAllFileStatSlims();
  // Start the next lookup at the first archive member, as a fresh open does.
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
    if (!fileStatSlimCache.empty()) {
      for (const auto& entry : fileStatSlimCache) {
        callback(std::string_view{entry.first});
      }
      return true;
    }

    return enumerateFileEntries([&callback](std::string_view path, uint32_t, uint32_t) { callback(path); });
  }

  // Callback receives (path, crc32, compressedSize) for each central-directory
  // entry. Always scans the central directory: the slim-stat cache does not
  // hold CRCs.
  template <typename F>
  bool enumerateFileEntries(F&& callback) {
    const bool wasOpen = isOpen();
    if (!wasOpen && !open()) {
      return false;
    }

    if (!loadZipDetails()) {
      if (!wasOpen) {
        close();
      }
      return false;
    }

    file.seek(zipDetails.centralDirOffset);

    uint32_t sig;
    char itemName[256];

    while (file.available()) {
      file.read(&sig, 4);
      if (sig != 0x02014b50) {
        break;
      }

      file.seekCur(12);
      uint32_t crc32, compressedSize;
      file.read(&crc32, 4);
      file.read(&compressedSize, 4);
      file.seekCur(4);
      uint16_t nameLen, m, k;
      file.read(&nameLen, 2);
      file.read(&m, 2);
      file.read(&k, 2);
      file.seekCur(12);

      if (nameLen < sizeof(itemName)) {
        file.read(itemName, nameLen);
        itemName[nameLen] = '\0';
        callback(std::string_view{itemName, nameLen}, crc32, compressedSize);
      } else {
        file.seekCur(nameLen);
      }

      file.seekCur(m + k);
    }

    if (!wasOpen) {
      close();
    }
    return true;
  }
};
