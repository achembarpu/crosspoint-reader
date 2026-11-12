#include "BookMetadataCache.h"

#include <BufferedFile.h>
#include <Logging.h>
#include <Serialization.h>
#include <Utf8.h>
#include <ZipFile.h>

#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

#include "FsHelpers.h"

namespace {
constexpr uint8_t BOOK_CACHE_VERSION = 11;  // v11: TOC titles stored without soft hyphens
constexpr char bookBinFile[] = "/book.bin";
constexpr char tmpBookBinFile[] = "/book.bin.tmp";
constexpr char tmpSpineBinFile[] = "/spine.bin.tmp";
constexpr char tmpTocBinFile[] = "/toc.bin.tmp";
// Buffer size for the buildBookBin streams. 3 buffers x 4KB, transient (freed on
// return); 4KB = 8 SD sectors per transfer, enough to stop the sector-cache thrash.
constexpr size_t BUILD_IO_BUFFER_SIZE = 4096;
// The render task and the main loop both ask for sizes.
std::mutex sizeWindowLock;

// Entry (de)serializers, templated so they run over HalFile and the Buffered*
// wrappers alike (two instantiations each -- a few hundred bytes of flash, in
// exchange for the build path streaming at SD speed instead of per-pod).
template <typename F>
uint32_t writeSpineEntryTo(F& file, const BookMetadataCache::SpineEntry& entry) {
  const uint32_t pos = file.position();
  serialization::writeString(file, entry.href);
  serialization::writePod(file, entry.cumulativeSize);
  serialization::writePod(file, entry.tocIndex);
  return pos;
}

template <typename F>
uint32_t writeTocEntryTo(F& file, const BookMetadataCache::TocEntry& entry) {
  const uint32_t pos = file.position();
  serialization::writeString(file, entry.title);
  serialization::writeString(file, entry.href);
  serialization::writeString(file, entry.anchor);
  serialization::writePod(file, entry.level);
  serialization::writePod(file, entry.spineIndex);
  return pos;
}

template <typename F>
BookMetadataCache::SpineEntry readSpineEntryFrom(F& file) {
  BookMetadataCache::SpineEntry entry;
  serialization::readString(file, entry.href);
  serialization::readPod(file, entry.cumulativeSize);
  serialization::readPod(file, entry.tocIndex);
  return entry;
}

template <typename F>
BookMetadataCache::TocEntry readTocEntryFrom(F& file) {
  BookMetadataCache::TocEntry entry;
  serialization::readString(file, entry.title);
  serialization::readString(file, entry.href);
  serialization::readString(file, entry.anchor);
  serialization::readPod(file, entry.level);
  serialization::readPod(file, entry.spineIndex);
  return entry;
}

template <typename T>
bool readBufferedPod(serialization::BufferedFileReader& reader, T& value) {
  return reader.read(&value, sizeof(value)) == sizeof(value);
}

bool readBufferedString(serialization::BufferedFileReader& reader, const size_t fileSize, std::string& value) {
  uint32_t length = 0;
  if (!readBufferedPod(reader, length)) return false;
  const size_t position = reader.position();
  if (position > fileSize || length > fileSize - position || length > value.max_size()) return false;
  value.resize(length);
  return length == 0 || reader.read(value.data(), length) == length;
}

bool readBufferedSpine(serialization::BufferedFileReader& reader, const size_t fileSize,
                       BookMetadataCache::SpineEntry& entry) {
  return readBufferedString(reader, fileSize, entry.href) && readBufferedPod(reader, entry.cumulativeSize) &&
         readBufferedPod(reader, entry.tocIndex);
}

bool readBufferedToc(serialization::BufferedFileReader& reader, const size_t fileSize,
                     BookMetadataCache::TocEntry& entry) {
  return readBufferedString(reader, fileSize, entry.title) && readBufferedString(reader, fileSize, entry.href) &&
         readBufferedString(reader, fileSize, entry.anchor) && readBufferedPod(reader, entry.level) &&
         readBufferedPod(reader, entry.spineIndex);
}

bool readCheckedSpine(HalFile& file, const size_t fileSize, BookMetadataCache::SpineEntry& entry) {
  return serialization::tryReadString(file, entry.href, fileSize) &&
         serialization::tryReadPod(file, entry.cumulativeSize) && serialization::tryReadPod(file, entry.tocIndex);
}
}  // namespace

/* ============= WRITING / BUILDING FUNCTIONS ================ */

bool BookMetadataCache::beginWrite() {
  buildMode = true;
  spineCount = 0;
  tocCount = 0;
  LOG_DBG("BMC", "Entering write mode");
  return true;
}

bool BookMetadataCache::beginContentOpfPass() {
  LOG_DBG("BMC", "Beginning content opf pass");

  // Open spine file for writing
  if (!Storage.openFileForWrite("BMC", cachePath + tmpSpineBinFile, spineFile)) {
    return false;
  }
  // Wrapper OOM is fine: createSpineEntry falls back to unbuffered writes.
  passOut = makeUniqueNoThrow<serialization::BufferedFileWriter>(spineFile, BUILD_IO_BUFFER_SIZE);
  return true;
}

bool BookMetadataCache::endContentOpfPass() {
  const bool flushed = !passOut || passOut->flush();
  passOut.reset();
  // Explicit close() required: member variable persists beyond function scope
  const bool closed = spineFile.close();
  if (!flushed || !closed) {
    LOG_ERR("BMC", "Failed writing spine tmp file");
  }
  return flushed && closed;
}

bool BookMetadataCache::beginTocPass() {
  LOG_DBG("BMC", "Beginning toc pass");
  tocPassFailed = false;

  if (!Storage.openFileForRead("BMC", cachePath + tmpSpineBinFile, spineFile)) {
    return false;
  }
  if (!Storage.openFileForWrite("BMC", cachePath + tmpTocBinFile, tocFile)) {
    // Explicit close() required: member variable persists beyond function scope
    spineFile.close();
    return false;
  }

  spineHrefIndex.reset();
  if (spineCount >= LARGE_SPINE_THRESHOLD) {
    spineHrefIndex = makeUniqueNoThrow<std::deque<SpineHrefIndexEntry>>();
    if (!spineHrefIndex) {
      // createTocEntry then scans the spine file for every TOC entry.
      LOG_ERR("BMC", "Failed to allocate %u B spine href index; scanning %d spine items per TOC entry",
              static_cast<unsigned>(sizeof(std::deque<SpineHrefIndexEntry>)), spineCount);
    }
  }
  if (spineHrefIndex) {
    spineHrefIndex->resize(spineCount);
    const size_t spineSize = spineFile.size();
    if (!spineFile.seek(0)) {
      spineHrefIndex.reset();
      tocFile.close();
      spineFile.close();
      return false;
    }
    for (int i = 0; i < spineCount; i++) {
      SpineEntry entry;
      if (!readCheckedSpine(spineFile, spineSize, entry)) {
        spineHrefIndex.reset();
        tocFile.close();
        spineFile.close();
        return false;
      }
      SpineHrefIndexEntry idx;
      idx.hrefHash = fnvHash64(entry.href);
      idx.hrefLen = static_cast<uint16_t>(entry.href.size());
      idx.spineIndex = static_cast<int16_t>(i);
      (*spineHrefIndex)[i] = idx;
    }
    std::sort(spineHrefIndex->begin(), spineHrefIndex->end(),
              [](const SpineHrefIndexEntry& a, const SpineHrefIndexEntry& b) {
                return a.hrefHash < b.hrefHash || (a.hrefHash == b.hrefHash && a.hrefLen < b.hrefLen);
              });
    if (!spineFile.seek(0)) {
      spineHrefIndex.reset();
      tocFile.close();
      spineFile.close();
      return false;
    }
    LOG_DBG("BMC", "Using fast index for %d spine items", spineCount);
  }

  // Wrapper OOM is fine: createTocEntry falls back to unbuffered writes.
  passOut = makeUniqueNoThrow<serialization::BufferedFileWriter>(tocFile, BUILD_IO_BUFFER_SIZE);
  return true;
}

bool BookMetadataCache::endTocPass() {
  const bool flushed = !passOut || passOut->flush();
  passOut.reset();
  if (!flushed) {
    LOG_ERR("BMC", "Failed writing toc tmp file");
  }
  // Explicit close() required: member variables persist beyond function scope
  const bool tocClosed = tocFile.close();
  const bool spineClosed = spineFile.close();

  spineHrefIndex.reset();

  return flushed && tocClosed && spineClosed && !tocPassFailed;
}

bool BookMetadataCache::endWrite() {
  if (!buildMode) {
    LOG_DBG("BMC", "endWrite called but not in build mode");
    return false;
  }

  buildMode = false;
  LOG_DBG("BMC", "Wrote %d spine, %d TOC entries", spineCount, tocCount);
  return true;
}

bool BookMetadataCache::buildBookBin(const std::string& epubPath, const BookMetadata& metadata) {
  // Keep existing metadata until the replacement has been completely written.
  const std::string tmpBookPath = cachePath + tmpBookBinFile;
  if (!Storage.openFileForWrite("BMC", tmpBookPath, bookFile)) {
    return false;
  }

  if (!Storage.openFileForRead("BMC", cachePath + tmpSpineBinFile, spineFile)) {
    // Explicit close() required: member variable persists beyond function scope
    bookFile.close();
    Storage.remove(tmpBookPath.c_str());
    return false;
  }

  if (!Storage.openFileForRead("BMC", cachePath + tmpTocBinFile, tocFile)) {
    // Explicit close() required: member variables persist beyond function scope
    bookFile.close();
    spineFile.close();
    Storage.remove(tmpBookPath.c_str());
    return false;
  }

  // Buffered streams for the whole build: every access below is sequential per
  // file, but interleaved ACROSS files, which thrashes SdFat's single shared
  // sector cache when unbuffered (one 512B SD transaction per 4-byte pod --
  // measured 31s for a 1,732-spine omnibus). Three 4KB buffers, freed on return.
  serialization::BufferedFileWriter bookOut(bookFile, BUILD_IO_BUFFER_SIZE);
  serialization::BufferedFileReader spineIn(spineFile, BUILD_IO_BUFFER_SIZE);
  serialization::BufferedFileReader tocIn(tocFile, BUILD_IO_BUFFER_SIZE);
  const size_t spineFileSize = spineFile.size();
  const size_t tocFileSize = tocFile.size();
  const auto failBuild = [&]() {
    bookOut.discard();
    bookFile.close();
    spineFile.close();
    tocFile.close();
    Storage.remove(tmpBookPath.c_str());
    return false;
  };

  constexpr uint32_t headerASize =
      sizeof(BOOK_CACHE_VERSION) + /* LUT Offset */ sizeof(uint32_t) + sizeof(spineCount) + sizeof(tocCount);
  const uint32_t metadataSize = metadata.title.size() + metadata.author.size() + metadata.language.size() +
                                metadata.coverItemHref.size() + metadata.textReferenceHref.size() +
                                sizeof(uint32_t) * 5;
  const uint32_t lutSize = sizeof(uint32_t) * spineCount + sizeof(uint32_t) * tocCount;
  const uint32_t lutOffset = headerASize + metadataSize;

  // Header A
  serialization::writePod(bookOut, BOOK_CACHE_VERSION);
  serialization::writePod(bookOut, lutOffset);
  serialization::writePod(bookOut, spineCount);
  serialization::writePod(bookOut, tocCount);
  // Metadata
  serialization::writeString(bookOut, metadata.title);
  serialization::writeString(bookOut, metadata.author);
  serialization::writeString(bookOut, metadata.language);
  serialization::writeString(bookOut, metadata.coverItemHref);
  serialization::writeString(bookOut, metadata.textReferenceHref);

  // Loop through spine entries, writing LUT positions
  if (!spineIn.seek(0)) return failBuild();
  for (int i = 0; i < spineCount; i++) {
    const uint32_t pos = spineIn.position();
    SpineEntry entry;
    if (!readBufferedSpine(spineIn, spineFileSize, entry)) return failBuild();
    serialization::writePod(bookOut, pos + lutOffset + lutSize);
  }
  // Total size of the spine tmp file: entries land in book.bin after the toc LUT
  // and the full spine block, so toc LUT positions are offset by it.
  const auto spineBytes = static_cast<uint32_t>(spineIn.position());

  // Loop through toc entries, writing LUT positions
  if (!tocIn.seek(0)) return failBuild();
  for (int i = 0; i < tocCount; i++) {
    const uint32_t pos = tocIn.position();
    TocEntry entry;
    if (!readBufferedToc(tocIn, tocFileSize, entry)) return failBuild();
    serialization::writePod(bookOut, pos + lutOffset + lutSize + spineBytes);
  }

  // LUTs complete
  // Loop through spines from spine file matching up TOC indexes, calculating cumulative size and writing to book.bin

  // Build spineIndex->tocIndex mapping in one pass (O(n) instead of O(n*m))
  std::deque<int16_t> spineToTocIndex(spineCount, -1);
  if (!tocIn.seek(0)) return failBuild();
  for (int j = 0; j < tocCount; j++) {
    TocEntry tocEntry;
    if (!readBufferedToc(tocIn, tocFileSize, tocEntry)) return failBuild();
    if (tocEntry.spineIndex >= 0 && tocEntry.spineIndex < spineCount) {
      if (spineToTocIndex[tocEntry.spineIndex] == -1) {
        spineToTocIndex[tocEntry.spineIndex] = static_cast<int16_t>(j);
      }
    }
  }

  const bool isZip = !FsHelpers::hasTxtExtension(epubPath) && !FsHelpers::hasMarkdownExtension(epubPath);
  ZipFile zip(epubPath);
  std::optional<std::deque<uint32_t>> spineSizes;
  size_t rawSize = 0;
  if (isZip) {
    // Pre-open zip file to speed up size calculations
    if (!zip.open()) {
      LOG_ERR("BMC", "Could not open EPUB zip for size calculations");
      return failBuild();
    }
    // NOTE: We intentionally skip calling loadAllFileStatSlims() here.
    // For large EPUBs (2000+ chapters), pre-loading all ZIP central directory entries
    // into memory causes OOM crashes on ESP32-C3's limited ~380KB RAM.
    // Instead, for large books we use a batch lookup that scans the ZIP central
    // directory once per chunk and matches against spine targets using hash comparison.
    // This is O(n*log(m)) instead of O(n*m) while avoiding memory exhaustion.
    // See: https://github.com/crosspoint-reader/crosspoint-reader/issues/134

    if (spineCount >= LARGE_SPINE_THRESHOLD) {
      LOG_DBG("BMC", "Using batch size lookup for %d spine items", spineCount);

      std::deque<ZipFile::SizeTarget> targets;
      spineSizes.emplace(spineCount, 0);
      int matched = 0;

      if (!spineIn.seek(0)) return failBuild();
      for (int i = 0; i < spineCount; i++) {
        SpineEntry entry;
        if (!readBufferedSpine(spineIn, spineFileSize, entry)) return failBuild();
        std::string path = FsHelpers::normalisePath(entry.href);

        ZipFile::SizeTarget t;
        t.hash = ZipFile::fnvHash64(path.c_str(), path.size());
        t.len = static_cast<uint16_t>(path.size());
        t.index = static_cast<uint16_t>(i);
        targets.push_back(t);
        // Targets take 16 B per spine item, so look sizes up 2,048 items at a time.
        if (targets.size() < 2048 && i + 1 < spineCount) continue;

        std::sort(targets.begin(), targets.end(), [](const ZipFile::SizeTarget& a, const ZipFile::SizeTarget& b) {
          return a.hash < b.hash || (a.hash == b.hash && a.len < b.len);
        });
        const int count = zip.fillUncompressedSizes(targets, *spineSizes);
        if (count < 0) return failBuild();
        matched += count;
        targets.clear();
      }
      LOG_DBG("BMC", "Batch lookup matched %d/%d spine items", matched, spineCount);
    }
  } else {
    HalFile rawFile;
    if (!Storage.openFileForRead("BMC", epubPath, rawFile)) return failBuild();
    rawSize = rawFile.size();
  }

  uint32_t cumSize = 0;
  if (!spineIn.seek(0)) return failBuild();
  int lastSpineTocIndex = -1;
  for (int i = 0; i < spineCount; i++) {
    SpineEntry spineEntry;
    if (!readBufferedSpine(spineIn, spineFileSize, spineEntry)) return failBuild();
    spineEntry.tocIndex = spineToTocIndex[i];
    if (spineEntry.tocIndex == -1) {
      if (isZip) {
        LOG_DBG("BMC", "Warning: Could not find TOC entry for spine item %d: %s, using title from last section", i,
                spineEntry.href.c_str());
      }
      spineEntry.tocIndex = lastSpineTocIndex;
    }
    lastSpineTocIndex = spineEntry.tocIndex;

    size_t itemSize = rawSize;
    if (isZip) {
      itemSize = spineSizes ? (*spineSizes)[i] : 0;
      if (itemSize == 0) {
        const std::string path = FsHelpers::normalisePath(spineEntry.href);
        if (!zip.getInflatedFileSize(path.c_str(), &itemSize)) {
          LOG_ERR("BMC", "Could not get size for spine item: %s", path.c_str());
          return failBuild();
        }
      }
    }

    cumSize += itemSize;
    spineEntry.cumulativeSize = cumSize;
    writeSpineEntryTo(bookOut, spineEntry);
  }
  spineSizes.reset();
  if (isZip && !zip.close()) return failBuild();

  // Loop through toc entries from toc file writing to book.bin
  if (!tocIn.seek(0)) return failBuild();
  for (int i = 0; i < tocCount; i++) {
    TocEntry tocEntry;
    if (!readBufferedToc(tocIn, tocFileSize, tocEntry)) return failBuild();
    writeTocEntryTo(bookOut, tocEntry);
  }

  const bool written = bookOut.flush();

  // Explicit close() required: member variables persist beyond function scope
  const bool bookClosed = bookFile.close();
  const bool spineClosed = spineFile.close();
  const bool tocClosed = tocFile.close();

  if (!written || !bookClosed || !spineClosed || !tocClosed) {
    LOG_ERR("BMC", "Failed writing or closing temporary book metadata");
    Storage.remove(tmpBookPath.c_str());
    return false;
  }

  // FAT replacement removes the old name before renaming. A power loss in
  // that window leaves a missing, regenerable cache and never alters progress.
  if (!Storage.replaceFile(tmpBookPath.c_str(), (cachePath + bookBinFile).c_str())) {
    LOG_ERR("BMC", "Failed publishing book metadata; retry required");
    return false;
  }

  LOG_DBG("BMC", "Successfully built book.bin");
  return true;
}

bool BookMetadataCache::cleanupTmpFiles() const {
  const auto spineBinFile = cachePath + tmpSpineBinFile;
  if (Storage.exists(spineBinFile.c_str())) {
    Storage.remove(spineBinFile.c_str());
  }
  const auto tocBinFile = cachePath + tmpTocBinFile;
  if (Storage.exists(tocBinFile.c_str())) {
    Storage.remove(tocBinFile.c_str());
  }
  return true;
}

uint32_t BookMetadataCache::writeSpineEntry(HalFile& file, const SpineEntry& entry) const {
  return writeSpineEntryTo(file, entry);
}

uint32_t BookMetadataCache::writeTocEntry(HalFile& file, const TocEntry& entry) const {
  return writeTocEntryTo(file, entry);
}

// Note: for the LUT to be accurate, this **MUST** be called for all spine items before `addTocEntry` is ever called
// this is because in this function we're marking positions of the items
void BookMetadataCache::createSpineEntry(const std::string& href) {
  if (!buildMode || !spineFile) {
    LOG_DBG("BMC", "createSpineEntry called but not in build mode");
    return;
  }

  const SpineEntry entry(href, 0, -1);
  if (passOut) {
    writeSpineEntryTo(*passOut, entry);
  } else {
    writeSpineEntry(spineFile, entry);
  }
  spineCount++;
}

void BookMetadataCache::createTocEntry(const std::string& title, const std::string& href, const std::string& anchor,
                                       const uint8_t level) {
  if (!buildMode || !tocFile || !spineFile || tocPassFailed) {
    LOG_DBG("BMC", "createTocEntry called but not in build mode");
    return;
  }

  int16_t spineIndex = -1;

  if (spineHrefIndex) {
    uint64_t targetHash = fnvHash64(href);
    uint16_t targetLen = static_cast<uint16_t>(href.size());

    auto it =
        std::lower_bound(spineHrefIndex->begin(), spineHrefIndex->end(), SpineHrefIndexEntry{targetHash, targetLen, 0},
                         [](const SpineHrefIndexEntry& a, const SpineHrefIndexEntry& b) {
                           return a.hrefHash < b.hrefHash || (a.hrefHash == b.hrefHash && a.hrefLen < b.hrefLen);
                         });

    while (it != spineHrefIndex->end() && it->hrefHash == targetHash && it->hrefLen == targetLen) {
      spineIndex = it->spineIndex;
      break;
    }

    if (spineIndex == -1) {
      LOG_DBG("BMC", "createTocEntry: Could not find spine item for TOC href %s", href.c_str());
    }
  } else {
    const size_t spineSize = spineFile.size();
    if (!spineFile.seek(0)) {
      tocPassFailed = true;
      return;
    }
    for (int i = 0; i < spineCount; i++) {
      SpineEntry spineEntry;
      if (!readCheckedSpine(spineFile, spineSize, spineEntry)) {
        tocPassFailed = true;
        return;
      }
      if (spineEntry.href == href) {
        spineIndex = static_cast<int16_t>(i);
        break;
      }
    }
    if (spineIndex == -1) {
      LOG_DBG("BMC", "createTocEntry: Could not find spine item for TOC href %s", href.c_str());
    }
  }

  // Tools that pre-hyphenate a book (Calibre's "Insert soft hyphens") also add U+00AD to the
  // nav document's titles. A title is drawn as stored, and the fonts draw U+00AD as a hyphen.
  // Removed before composing, so a base letter and its mark on either side of one still combine.
  std::string storedTitle = title;
  for (size_t pos = 0; (pos = storedTitle.find("\xC2\xAD", pos)) != std::string::npos;) storedTitle.erase(pos, 2);
  // Compose the title to NFC at index time so the cache stores precomposed glyphs;
  // device fonts have no combining-mark positioning, so NFD titles render broken.
  storedTitle = utf8ComposeNfc(storedTitle);
  const TocEntry entry(std::move(storedTitle), href, anchor, level, spineIndex);
  if (passOut) {
    writeTocEntryTo(*passOut, entry);
  } else {
    writeTocEntry(tocFile, entry);
  }
  tocCount++;
}

/* ============= READING / LOADING FUNCTIONS ================ */

BookMetadataCache::LoadResult BookMetadataCache::load() {
  loaded = false;
  windowFirst = -1;
  windowStarts.clear();
  bookSize = 0;
  const std::string path = cachePath + bookBinFile;
  if (!Storage.openFileForRead("BMC", path, bookFile)) {
    // Prove a missing component by scanning its parent. A failed open alone
    // could mean an I/O error, so it must not trigger a destructive rebuild.
    std::string component = path;
    while (component.size() > 1) {
      if (Storage.isPathDefinitelyAbsent(component)) return LoadResult::Rebuild;
      const size_t slash = component.rfind('/');
      if (slash == std::string::npos || slash == 0) break;
      component.resize(slash);
    }
    return LoadResult::Unavailable;
  }

  const auto unavailable = [this]() {
    bookFile.close();
    return LoadResult::Unavailable;
  };
  uint8_t version = 0;
  if (!serialization::tryReadPod(bookFile, version)) return unavailable();
  if (version != BOOK_CACHE_VERSION) {
    LOG_DBG("BMC", "Cache version mismatch: expected %d, got %d", BOOK_CACHE_VERSION, version);
    if (!bookFile.close()) return LoadResult::Unavailable;
    return LoadResult::Rebuild;
  }

  const size_t fileSize = bookFile.size();
  if (!serialization::tryReadPod(bookFile, lutOffset) || !serialization::tryReadPod(bookFile, spineCount) ||
      !serialization::tryReadPod(bookFile, tocCount) ||
      !serialization::tryReadString(bookFile, coreMetadata.title, lutOffset) ||
      !serialization::tryReadString(bookFile, coreMetadata.author, lutOffset) ||
      !serialization::tryReadString(bookFile, coreMetadata.language, lutOffset) ||
      !serialization::tryReadString(bookFile, coreMetadata.coverItemHref, lutOffset) ||
      !serialization::tryReadString(bookFile, coreMetadata.textReferenceHref, lutOffset))
    return unavailable();

  // Spine entries follow the LUTs in index order; keep every SIZE_WINDOW-th cumulative size.
  const uint32_t lutSize = (static_cast<uint32_t>(spineCount) + tocCount) * sizeof(uint32_t);
  if (bookFile.position() != lutOffset || lutOffset > fileSize || lutSize > fileSize - lutOffset ||
      !bookFile.seek(static_cast<size_t>(lutOffset) + lutSize))
    return unavailable();
  const size_t spineStart = static_cast<size_t>(lutOffset) + lutSize;
  constexpr size_t minSpineEntryBytes = sizeof(uint32_t) * 2 + sizeof(int16_t);
  if (spineCount > (fileSize - spineStart) / minSpineEntryBytes) return unavailable();
  windowStarts.reserve((spineCount + SIZE_WINDOW - 1) / SIZE_WINDOW);
  for (uint16_t i = 0; i < spineCount; i++) {
    if (i % SIZE_WINDOW == 0) windowStarts.push_back(bookSize);
    uint32_t hrefLength = 0;
    if (!serialization::tryReadPod(bookFile, hrefLength)) return unavailable();
    const size_t hrefStart = bookFile.position();
    constexpr size_t trailingBytes = sizeof(uint32_t) + sizeof(int16_t);
    uint8_t trailing[trailingBytes];
    if (hrefStart > fileSize || fileSize - hrefStart < trailingBytes ||
        hrefLength > fileSize - hrefStart - trailingBytes || !bookFile.seek(hrefStart + hrefLength) ||
        bookFile.read(trailing, sizeof(trailing)) != sizeof(trailing))
      return unavailable();
    memcpy(&bookSize, trailing, sizeof(bookSize));
  }

  loaded = true;
  LOG_DBG("BMC", "Loaded cache data: %d spine, %d TOC entries", spineCount, tocCount);
  return LoadResult::Loaded;
}

uint32_t BookMetadataCache::getCumulativeSize(const int index) const {
  if (!loaded || index < 0 || index >= spineCount) {
    return 0;
  }
  // Window edges come from RAM, so a page at a window's first item does not read the one before.
  if (index == spineCount - 1) return bookSize;
  const int first = index / SIZE_WINDOW * SIZE_WINDOW;
  if (index - first == SIZE_WINDOW - 1) return windowStarts[index / SIZE_WINDOW + 1];
  std::lock_guard<std::mutex> lock(sizeWindowLock);
  // A failed read answers the total before the window.
  if (windowFirst != first && !fillWindow(first)) return windowStarts[index / SIZE_WINDOW];
  return window[index - first];
}

bool BookMetadataCache::fillWindow(const int first) const {
  windowFirst = -1;
  // Own handle: getSpineEntry() moves bookFile.
  HalFile file;
  uint32_t pos = 0;
  const auto u32 = [&file](uint32_t& v) { return file.read(&v, sizeof(v)) == static_cast<int>(sizeof(v)); };
  bool ok = Storage.openFileForRead("BMC", cachePath + bookBinFile, file) &&
            file.seek(lutOffset + sizeof(uint32_t) * first) && u32(pos) && file.seek(pos);
  // Spine entry: href length, href, cumulative size, TOC index.
  for (int i = 0; ok && i < SIZE_WINDOW && first + i < spineCount; i++) {
    uint32_t hrefLen = 0;
    ok = u32(hrefLen) && file.seek(file.position() + hrefLen) && u32(window[i]) &&
         file.seek(file.position() + sizeof(int16_t));
  }
  if (ok) windowFirst = first;
  return ok;
}

int BookMetadataCache::getSpineIndexForSize(const uint32_t size) const {
  if (!loaded || spineCount == 0 || size > bookSize) return -1;
  // windowStarts[w] is the total through item w * SIZE_WINDOW - 1, so the answer lies in the window
  // before the first start that reaches `size`. Its last total comes from RAM and always reaches it.
  const auto next = std::lower_bound(windowStarts.begin() + 1, windowStarts.end(), size);
  const int first = static_cast<int>(next - windowStarts.begin() - 1) * SIZE_WINDOW;
  const int last = std::min<int>(spineCount, first + SIZE_WINDOW) - 1;
  std::lock_guard<std::mutex> lock(sizeWindowLock);
  // One refill attempt; on failure every total in the window falls back below `size`, as before.
  if (windowFirst != first && !fillWindow(first)) return last;
  for (int i = first; i < last; i++) {
    if (window[i - first] >= size) return i;
  }
  return last;
}

BookMetadataCache::SpineEntry BookMetadataCache::getSpineEntry(const int index) {
  if (!loaded) {
    LOG_ERR("BMC", "getSpineEntry called but cache not loaded");
    return {};
  }

  if (index < 0 || index >= static_cast<int>(spineCount)) {
    LOG_ERR("BMC", "getSpineEntry index %d out of range", index);
    return {};
  }

  // Seek to spine LUT item, read from LUT and get out data
  bookFile.seek(lutOffset + sizeof(uint32_t) * index);
  uint32_t spineEntryPos;
  serialization::readPod(bookFile, spineEntryPos);
  bookFile.seek(spineEntryPos);
  return readSpineEntry(bookFile);
}

BookMetadataCache::TocEntry BookMetadataCache::getTocEntry(const int index) {
  if (!loaded) {
    LOG_ERR("BMC", "getTocEntry called but cache not loaded");
    return {};
  }

  if (index < 0 || index >= static_cast<int>(tocCount)) {
    LOG_ERR("BMC", "getTocEntry index %d out of range", index);
    return {};
  }

  // Seek to TOC LUT item, read from LUT and get out data
  bookFile.seek(lutOffset + sizeof(uint32_t) * spineCount + sizeof(uint32_t) * index);
  uint32_t tocEntryPos;
  serialization::readPod(bookFile, tocEntryPos);
  bookFile.seek(tocEntryPos);
  return readTocEntry(bookFile);
}

int BookMetadataCache::getSpineTocIndex(const int index) {
  if (!loaded || index < 0 || index >= static_cast<int>(spineCount)) return -1;
  HalStorage::ExclusiveStorage storage;
  uint32_t entryPos = 0;
  uint32_t hrefLength = 0;
  int16_t tocIndex = -1;
  const uint64_t fileSize = bookFile.fileSize64();
  const uint64_t lutPos = static_cast<uint64_t>(lutOffset) + sizeof(uint32_t) * static_cast<uint64_t>(index);
  if (lutPos > fileSize || fileSize - lutPos < sizeof(entryPos) || !bookFile.seek64(lutPos) ||
      !serialization::tryReadPod(bookFile, entryPos) || entryPos > fileSize ||
      fileSize - entryPos < sizeof(hrefLength) || !bookFile.seek64(entryPos) ||
      !serialization::tryReadPod(bookFile, hrefLength))
    return -1;
  const uint64_t afterLength = static_cast<uint64_t>(entryPos) + sizeof(hrefLength);
  const uint64_t tail = sizeof(uint32_t) + sizeof(tocIndex);
  if (fileSize - afterLength < tail || hrefLength > fileSize - afterLength - tail ||
      !bookFile.seek64(afterLength + hrefLength + sizeof(uint32_t)) || !serialization::tryReadPod(bookFile, tocIndex))
    return -1;
  return tocIndex;
}

std::string BookMetadataCache::getTocTitle(const int index) {
  if (!loaded || index < 0 || index >= static_cast<int>(tocCount)) return {};
  HalStorage::ExclusiveStorage storage;
  uint32_t entryPos = 0;
  uint32_t titleLength = 0;
  const uint64_t fileSize = bookFile.fileSize64();
  const uint64_t lutPos = static_cast<uint64_t>(lutOffset) +
                          sizeof(uint32_t) * (static_cast<uint64_t>(spineCount) + static_cast<uint64_t>(index));
  std::string title;
  if (lutPos > fileSize || fileSize - lutPos < sizeof(entryPos) || !bookFile.seek64(lutPos) ||
      !serialization::tryReadPod(bookFile, entryPos) || entryPos > fileSize || fileSize - entryPos < sizeof(uint32_t) ||
      !bookFile.seek64(entryPos) || !serialization::tryReadPod(bookFile, titleLength))
    return {};
  const uint64_t afterLength = static_cast<uint64_t>(entryPos) + sizeof(titleLength);
  if (titleLength > fileSize - afterLength || titleLength > title.max_size() ||
      titleLength > static_cast<uint32_t>(std::numeric_limits<int>::max()))
    return {};
  title.resize(titleLength);
  if (titleLength && bookFile.read(&title[0], titleLength) != static_cast<int>(titleLength)) return {};
  return title;
}

BookMetadataCache::SpineEntry BookMetadataCache::readSpineEntry(HalFile& file) const {
  return readSpineEntryFrom(file);
}

BookMetadataCache::TocEntry BookMetadataCache::readTocEntry(HalFile& file) const { return readTocEntryFrom(file); }
