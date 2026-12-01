#pragma once

#include <BufferedFile.h>
#include <HalStorage.h>

#include <algorithm>
#include <deque>
#include <memory>
#include <string>
#include <vector>

class BookMetadataCache {
 public:
  enum class LoadResult { Loaded, Rebuild, Unavailable };
  struct ProgressSnapshot {
    uint16_t spineCount = 0;
    uint32_t previous = 0;
    uint32_t current = 0;
    uint32_t total = 0;
  };
  // Read only entries needed for Home progress. Does not validate unrelated entries.
  static bool readProgressSnapshot(const std::string& cachePath, int spineIndex, ProgressSnapshot& out);
  struct BookMetadata {
    std::string title;
    std::string author;
    std::string language;
    std::string coverItemHref;
    std::string textReferenceHref;
  };

  struct SpineEntry {
    std::string href;
    uint32_t cumulativeSize;
    int16_t tocIndex;

    SpineEntry() : cumulativeSize(0), tocIndex(-1) {}
    SpineEntry(std::string href, const uint32_t cumulativeSize, const int16_t tocIndex)
        : href(std::move(href)), cumulativeSize(cumulativeSize), tocIndex(tocIndex) {}
  };

  struct TocEntry {
    std::string title;
    std::string href;
    std::string anchor;
    uint8_t level;
    int16_t spineIndex;

    TocEntry() : level(0), spineIndex(-1) {}
    TocEntry(std::string title, std::string href, std::string anchor, const uint8_t level, const int16_t spineIndex)
        : title(std::move(title)),
          href(std::move(href)),
          anchor(std::move(anchor)),
          level(level),
          spineIndex(spineIndex) {}
  };

 private:
  std::string cachePath;
  uint32_t lutOffset;
  uint16_t spineCount;
  uint16_t tocCount;
  bool loaded;
  bool buildMode;
  bool tocPassFailed = false;

  HalFile bookFile;
  // Temp file handles during build
  HalFile spineFile;
  HalFile tocFile;
  // Buffers the per-entry tmp-file writes during the OPF/TOC passes: those
  // writes interleave with zip-inflate SD reads, and unbuffered they thrash
  // SdFat's shared sector cache (one 512B transaction per 4-byte pod). One
  // wrapper serves whichever pass is active (spine, then toc).
  std::unique_ptr<serialization::BufferedFileWriter> passOut;

  // Cumulative spine sizes stay in book.bin; RAM holds every SIZE_WINDOW-th one and one window.
  static constexpr int SIZE_WINDOW = 32;
  std::unique_ptr<uint32_t[]> windowStarts;  // total before item w * SIZE_WINDOW
  uint16_t windowStartCount = 0;
  uint16_t windowStartCapacity = 0;
  uint32_t bookSize = 0;
  mutable int windowFirst = -1;
  mutable uint32_t window[SIZE_WINDOW] = {};
  bool fillWindow(int first) const;  // caller holds sizeWindowLock

  // Transient TOC lookup index; allocation failure falls back to spine scans.
  struct SpineHrefIndexEntry {
    uint64_t hrefHash;
    uint32_t fileOffset;
    uint16_t spineIndex;
  };
  struct SpineHrefIndex {
    static constexpr size_t SLAB_SIZE = 256;
    struct Slab {
      std::unique_ptr<uint64_t[]> hashes;
      std::unique_ptr<uint32_t[]> offsets;
      std::unique_ptr<uint16_t[]> indices;
    };
    std::unique_ptr<Slab[]> slabs;
    size_t count = 0;

    bool allocate(size_t entryCount);
    SpineHrefIndexEntry at(size_t index) const;
    void set(size_t index, const SpineHrefIndexEntry& entry);
    void swapEntries(size_t a, size_t b);
    void sort();
    size_t lowerBound(uint64_t hash) const;
  };
  static constexpr uint16_t TOC_INDEX_THRESHOLD = 32;

  // FNV-1a 64-bit hash function
  static uint64_t fnvHash64(const std::string& s) {
    uint64_t hash = 14695981039346656037ull;
    for (char c : s) {
      hash ^= static_cast<uint8_t>(c);
      hash *= 1099511628211ull;
    }
    return hash;
  }

  uint32_t writeSpineEntry(HalFile& file, const SpineEntry& entry) const;
  uint32_t writeTocEntry(HalFile& file, const TocEntry& entry) const;
  SpineEntry readSpineEntry(HalFile& file) const;
  TocEntry readTocEntry(HalFile& file) const;

 public:
  BookMetadata coreMetadata;

  explicit BookMetadataCache(std::string cachePath)
      : cachePath(std::move(cachePath)), lutOffset(0), spineCount(0), tocCount(0), loaded(false), buildMode(false) {}
  ~BookMetadataCache() = default;

  // Building phase (stream to disk immediately)
  bool beginWrite();
  bool beginContentOpfPass();
  void createSpineEntry(const std::string& href);
  bool endContentOpfPass();
  bool beginTocPass();
  void createTocEntry(const std::string& title, const std::string& href, const std::string& anchor, uint8_t level);
  bool endTocPass();
  bool endWrite();
  bool cleanupTmpFiles() const;

  // Post-processing to update mappings and sizes
  bool buildBookBin(const std::string& epubPath, const BookMetadata& metadata);

  // Reading phase (read mode)
  LoadResult load();
  bool closeReadFile() {
    const bool closed = !bookFile || bookFile.close();
    if (closed) loaded = false;
    return closed;
  }
  SpineEntry getSpineEntry(int index);
  TocEntry getTocEntry(int index);
  // Read only the fields needed by reader status, without allocating hrefs.
  int getSpineTocIndex(int index);
  std::string getTocTitle(int index);
  // Cumulative byte size up to and including the given spine item (0 if out of range
  // or not loaded).
  uint32_t getCumulativeSize(int index) const;
  // First spine index whose cumulative size reaches `size` (-1 past the end or not loaded). Reads at most one window.
  int getSpineIndexForSize(uint32_t size) const;
  int getSpineCount() const { return spineCount; }
  int getTocCount() const { return tocCount; }
  bool isLoaded() const { return loaded; }
};
