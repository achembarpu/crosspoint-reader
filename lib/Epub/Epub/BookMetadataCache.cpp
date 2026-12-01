#include "BookMetadataCache.h"

#include <BufferedFile.h>
#include <Logging.h>
#include <Serialization.h>
#include <Utf8.h>
#include <ZipFile.h>

#include <cstring>
#include <limits>
#include <mutex>
#include <utility>

#include "FsHelpers.h"

namespace {
constexpr uint8_t BOOK_CACHE_VERSION = 10;  // v10: ignore ambiguous guide text references
constexpr char bookBinFile[] = "/book.bin";
constexpr char tmpBookBinFile[] = "/book.bin.tmp";
constexpr char tmpSpineBinFile[] = "/spine.bin.tmp";
constexpr char tmpTocBinFile[] = "/toc.bin.tmp";
// Buffer size for the buildBookBin streams. 3 buffers x 4KB, transient (freed on
// return); 4KB = 8 SD sectors per transfer, enough to stop the sector-cache thrash.
constexpr size_t BUILD_IO_BUFFER_SIZE = 4096;
// The render task and the main loop both ask for sizes.
std::mutex sizeWindowLock;

// Old v10 caches can contain discretionary hyphens in titles. Normalize on
// read as well as write so existing books do not need to be reindexed.
std::string normalizeTocTitle(std::string title, bool composeAlways = false) {
  if (title.find("\xC2\xAD") == std::string::npos) {
    if (composeAlways) return utf8ComposeNfc(std::move(title));
    return title;
  }
  size_t out = 0;
  for (size_t in = 0; in < title.size();) {
    if (static_cast<unsigned char>(title[in]) == 0xC2 && in + 1 < title.size() &&
        static_cast<unsigned char>(title[in + 1]) == 0xAD) {
      in += 2;
    } else {
      title[out++] = title[in++];
    }
  }
  title.resize(out);
  return utf8ComposeNfc(std::move(title));
}

// Chunked so book indexing does not require a single large contiguous block.
class TocSpineMap {
  static constexpr size_t SLAB_SIZE = 256;
  std::unique_ptr<std::unique_ptr<int16_t[]>[]> slabs;

 public:
  bool allocate(const size_t count) {
    const size_t slabCount = (count + SLAB_SIZE - 1) / SLAB_SIZE;
    slabs = makeUniqueNoThrow<std::unique_ptr<int16_t[]>[]>(slabCount);
    if (!slabs) return false;
    for (size_t i = 0; i < slabCount; ++i) {
      const size_t entries = std::min(SLAB_SIZE, count - i * SLAB_SIZE);
      slabs[i] = makeUniqueNoThrow<int16_t[]>(entries);
      if (!slabs[i]) return false;
      std::fill_n(slabs[i].get(), entries, -1);
    }
    return true;
  }

  int16_t& operator[](const size_t index) { return slabs[index / SLAB_SIZE][index % SLAB_SIZE]; }
};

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
  entry.title = normalizeTocTitle(std::move(entry.title));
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

// Read a TOC record without keeping title or anchor strings in memory.
// When copying to book.bin, the caller writes the resolved spine index.
bool readTocRecord(serialization::BufferedFileReader& reader, const size_t fileSize, std::string* href, size_t* maxHref,
                   serialization::BufferedFileWriter* output) {
  uint8_t buffer[64];
  for (int field = 0; field < 3; ++field) {
    uint32_t length = 0;
    if (!readBufferedPod(reader, length)) return false;
    const size_t position = reader.position();
    if (position > fileSize || length > fileSize - position || length > std::string{}.max_size()) return false;
    if (field == 1 && maxHref) *maxHref = std::max(*maxHref, static_cast<size_t>(length));
    if (output) serialization::writePod(*output, length);
    if (field == 1 && href) {
      href->resize(length);
      if (length && reader.read(href->data(), length) != length) return false;
      if (output && length) output->write(href->data(), length);
    } else if (output) {
      size_t remaining = length;
      while (remaining) {
        const size_t bytes = std::min(remaining, sizeof(buffer));
        if (reader.read(buffer, bytes) != bytes) return false;
        output->write(buffer, bytes);
        remaining -= bytes;
      }
    } else if (!reader.seek(position + length)) {
      return false;
    }
  }
  uint8_t level = 0;
  int16_t oldSpine = 0;
  if (!readBufferedPod(reader, level) || !readBufferedPod(reader, oldSpine)) return false;
  if (output) serialization::writePod(*output, level);
  return true;
}

bool readCheckedSpine(HalFile& file, const size_t fileSize, BookMetadataCache::SpineEntry& entry) {
  return serialization::tryReadString(file, entry.href, fileSize) &&
         serialization::tryReadPod(file, entry.cumulativeSize) && serialization::tryReadPod(file, entry.tocIndex);
}

enum class SpineIndexReadResult { Ok, TooLong, Error };

// Hash or compare a spine href without allocating a temporary string.
SpineIndexReadResult readIndexedSpine(serialization::BufferedFileReader& file, const size_t fileSize, uint64_t& hash,
                                      uint16_t& length, const std::string* expected = nullptr,
                                      bool* matches = nullptr) {
  uint32_t hrefLength = 0;
  if (!readBufferedPod(file, hrefLength)) return SpineIndexReadResult::Error;
  const size_t start = file.position();
  constexpr size_t trailingBytes = sizeof(uint32_t) + sizeof(int16_t);
  if (start > fileSize || fileSize - start < trailingBytes || hrefLength > fileSize - start - trailingBytes)
    return SpineIndexReadResult::Error;
  if (hrefLength > UINT16_MAX) return SpineIndexReadResult::TooLong;

  uint64_t value = 14695981039346656037ull;
  bool equal = !expected || expected->size() == hrefLength;
  uint8_t buffer[64];
  for (size_t offset = 0; offset < hrefLength;) {
    const size_t bytes = std::min(sizeof(buffer), static_cast<size_t>(hrefLength) - offset);
    if (file.read(buffer, bytes) != bytes) return SpineIndexReadResult::Error;
    if (expected) {
      if (equal && memcmp(buffer, expected->data() + offset, bytes) != 0) equal = false;
    } else {
      for (size_t i = 0; i < bytes; ++i) value = (value ^ buffer[i]) * 1099511628211ull;
    }
    offset += bytes;
  }
  uint32_t cumulativeSize = 0;
  int16_t tocIndex = 0;
  if (!readBufferedPod(file, cumulativeSize) || !readBufferedPod(file, tocIndex)) return SpineIndexReadResult::Error;
  hash = value;
  length = static_cast<uint16_t>(hrefLength);
  if (matches) *matches = equal;
  return SpineIndexReadResult::Ok;
}
}  // namespace

bool BookMetadataCache::SpineHrefIndex::allocate(const size_t entryCount) {
  const size_t slabCount = (entryCount + SLAB_SIZE - 1) / SLAB_SIZE;
  slabs = makeUniqueNoThrow<Slab[]>(slabCount);
  if (!slabs) return false;
  for (size_t i = 0; i < slabCount; ++i) {
    const size_t entries = std::min(SLAB_SIZE, entryCount - i * SLAB_SIZE);
    slabs[i].hashes = makeUniqueNoThrow<uint64_t[]>(entries);
    if (!slabs[i].hashes) return false;
    slabs[i].offsets = makeUniqueNoThrow<uint32_t[]>(entries);
    if (!slabs[i].offsets) return false;
    slabs[i].indices = makeUniqueNoThrow<uint16_t[]>(entries);
    if (!slabs[i].indices) return false;
  }
  count = entryCount;
  return true;
}

BookMetadataCache::SpineHrefIndexEntry BookMetadataCache::SpineHrefIndex::at(const size_t index) const {
  const auto& slab = slabs[index / SLAB_SIZE];
  const size_t offset = index % SLAB_SIZE;
  return {slab.hashes[offset], slab.offsets[offset], slab.indices[offset]};
}

void BookMetadataCache::SpineHrefIndex::set(const size_t index, const SpineHrefIndexEntry& entry) {
  auto& slab = slabs[index / SLAB_SIZE];
  const size_t offset = index % SLAB_SIZE;
  slab.hashes[offset] = entry.hrefHash;
  slab.offsets[offset] = entry.fileOffset;
  slab.indices[offset] = entry.spineIndex;
}

void BookMetadataCache::SpineHrefIndex::swapEntries(const size_t a, const size_t b) {
  const auto first = at(a);
  set(a, at(b));
  set(b, first);
}

void BookMetadataCache::SpineHrefIndex::sort() {
  const auto less = [](const SpineHrefIndexEntry& a, const SpineHrefIndexEntry& b) {
    return a.hrefHash < b.hrefHash || (a.hrefHash == b.hrefHash && a.spineIndex < b.spineIndex);
  };
  const auto siftDown = [&](size_t root, const size_t end) {
    while (root < end / 2) {
      size_t child = root * 2 + 1;
      if (child + 1 < end && less(at(child), at(child + 1))) ++child;
      if (!less(at(root), at(child))) break;
      swapEntries(root, child);
      root = child;
    }
  };
  // Iterative heapsort keeps worst-case O(n log n) without recursive stack use.
  for (size_t i = count / 2; i > 0;) siftDown(--i, count);
  for (size_t end = count; end > 1;) {
    swapEntries(0, --end);
    siftDown(0, end);
  }
}

size_t BookMetadataCache::SpineHrefIndex::lowerBound(const uint64_t hash) const {
  size_t first = 0, end = count;
  while (first < end) {
    const size_t mid = first + (end - first) / 2;
    if (at(mid).hrefHash < hash)
      first = mid + 1;
    else
      end = mid;
  }
  return first;
}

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

  // Loop through toc entries, writing LUT positions and sizing the href buffer.
  size_t maxTocHref = 0;
  if (!tocIn.seek(0)) return failBuild();
  for (int i = 0; i < tocCount; i++) {
    const uint32_t pos = tocIn.position();
    if (!readTocRecord(tocIn, tocFileSize, nullptr, &maxTocHref, nullptr)) return failBuild();
    serialization::writePod(bookOut, pos + lutOffset + lutSize + spineBytes);
  }

  // LUTs complete
  // Loop through spines from spine file matching up TOC indexes, calculating cumulative size and writing to book.bin

  // Resolve TOC hrefs only after parsing has released its inflate and XML buffers.
  // The buffered spine reader is its handle's sole accessor throughout.
  std::unique_ptr<SpineHrefIndex> hrefIndex;
  const auto prepareHrefIndex = [&]() {
    hrefIndex.reset();
    if (spineCount < TOC_INDEX_THRESHOLD || tocCount < 8) return true;
    hrefIndex = makeUniqueNoThrow<SpineHrefIndex>();
    if (hrefIndex && !hrefIndex->allocate(spineCount)) hrefIndex.reset();
    if (!hrefIndex) return true;  // Checked low-memory scan below.
    if (!spineIn.seek(0)) return false;
    for (int i = 0; i < spineCount; ++i) {
      const size_t offset = spineIn.position();
      uint64_t hash = 0;
      uint16_t length = 0;
      const auto result = readIndexedSpine(spineIn, spineFileSize, hash, length);
      if (result == SpineIndexReadResult::Error) return false;
      if (result == SpineIndexReadResult::TooLong || offset > UINT32_MAX) {
        hrefIndex.reset();
        return true;
      }
      hrefIndex->set(i, {hash, static_cast<uint32_t>(offset), static_cast<uint16_t>(i)});
    }
    hrefIndex->sort();
    return true;
  };
  const auto resolveSpine = [&](const std::string& href, int16_t& result) {
    result = -1;
    if (hrefIndex && href.size() <= UINT16_MAX) {
      const uint64_t targetHash = fnvHash64(href);
      size_t index = hrefIndex->lowerBound(targetHash);
      while (index < spineCount) {
        const auto item = hrefIndex->at(index++);
        if (item.hrefHash != targetHash) break;
        uint64_t hash = 0;
        uint16_t length = 0;
        bool matches = false;
        if (!spineIn.seek(item.fileOffset) ||
            readIndexedSpine(spineIn, spineFileSize, hash, length, &href, &matches) != SpineIndexReadResult::Ok)
          return false;
        if (matches) {
          result = static_cast<int16_t>(item.spineIndex);
          break;
        }
      }
      return true;
    }
    if (!spineIn.seek(0)) return false;
    for (int i = 0; i < spineCount; ++i) {
      const size_t offset = spineIn.position();
      uint64_t hash = 0;
      uint16_t length = 0;
      bool matches = false;
      const auto status = readIndexedSpine(spineIn, spineFileSize, hash, length, &href, &matches);
      if (status == SpineIndexReadResult::Error) return false;
      if (status == SpineIndexReadResult::TooLong) {
        SpineEntry entry;
        if (!spineIn.seek(offset) || !readBufferedSpine(spineIn, spineFileSize, entry)) return false;
        matches = entry.href == href;
      }
      if (matches) {
        result = static_cast<int16_t>(i);
        break;
      }
    }
    return true;
  };
  std::string tocHref;
  {
    // Use a sparse map when there are far fewer TOC entries than spine items.
    struct TocSpinePair {
      uint16_t spineIndex;
      uint16_t tocIndex;
    };
    std::unique_ptr<TocSpinePair[]> sparseMap;
    if (tocCount > 0 && static_cast<uint32_t>(tocCount) * 2 < spineCount)
      sparseMap = makeUniqueNoThrow<TocSpinePair[]>(tocCount);
    TocSpineMap denseMap;
    const bool useDenseMap = tocCount > 0 && !sparseMap;
    if (useDenseMap && !denseMap.allocate(spineCount)) {
      LOG_ERR("BMC", "Could not allocate TOC-to-spine map");
      return failBuild();
    }
    size_t sparseCount = 0;
    tocHref.reserve(maxTocHref);
    if (!prepareHrefIndex()) return failBuild();
    if (!tocIn.seek(0)) return failBuild();
    for (int j = 0; j < tocCount; j++) {
      int16_t spineIndex = -1;
      if (!readTocRecord(tocIn, tocFileSize, &tocHref, nullptr, nullptr) || !resolveSpine(tocHref, spineIndex))
        return failBuild();
      if (spineIndex < 0 || spineIndex >= spineCount) continue;
      if (sparseMap) {
        sparseMap[sparseCount++] = {static_cast<uint16_t>(spineIndex), static_cast<uint16_t>(j)};
      } else if (denseMap[spineIndex] == -1) {
        denseMap[spineIndex] = static_cast<int16_t>(j);
      }
    }
    if (sparseMap) {
      const auto less = [](const TocSpinePair& a, const TocSpinePair& b) {
        return a.spineIndex < b.spineIndex || (a.spineIndex == b.spineIndex && a.tocIndex < b.tocIndex);
      };
      const auto siftDown = [&](size_t root, const size_t end) {
        while (root < end / 2) {
          size_t child = root * 2 + 1;
          if (child + 1 < end && less(sparseMap[child], sparseMap[child + 1])) ++child;
          if (!less(sparseMap[root], sparseMap[child])) break;
          std::swap(sparseMap[root], sparseMap[child]);
          root = child;
        }
      };
      for (size_t i = sparseCount / 2; i > 0;) siftDown(--i, sparseCount);
      for (size_t end = sparseCount; end > 1;) {
        std::swap(sparseMap[0], sparseMap[--end]);
        siftDown(0, end);
      }
    }

    // ZIP lookup can require substantial scratch; release the temporary index and href.
    hrefIndex.reset();
    std::string{}.swap(tocHref);

    const bool isZip = !FsHelpers::hasTxtExtension(epubPath) && !FsHelpers::hasMarkdownExtension(epubPath);
    ZipFile::SizeIndex sizeIndex;
    ZipFile zip(epubPath);
    size_t rawSize = 0;
    if (isZip) {
      // Pre-open zip file to speed up size calculations
      if (!zip.open()) {
        LOG_ERR("BMC", "Could not open EPUB zip for size calculations");
        return failBuild();
      }
      if (spineCount >= 8) zip.enableSizeIndex(sizeIndex, cachePath);
    } else {
      HalFile rawFile;
      if (!Storage.openFileForRead("BMC", epubPath, rawFile)) return failBuild();
      rawSize = rawFile.size();
    }

    uint32_t cumSize = 0;
    if (!spineIn.seek(0)) return failBuild();
    int lastSpineTocIndex = -1;
    size_t sparsePosition = 0;
    for (int i = 0; i < spineCount; i++) {
      SpineEntry spineEntry;
      if (!readBufferedSpine(spineIn, spineFileSize, spineEntry)) return failBuild();
      spineEntry.tocIndex = -1;
      if (sparseMap) {
        while (sparsePosition < sparseCount && sparseMap[sparsePosition].spineIndex < i) ++sparsePosition;
        if (sparsePosition < sparseCount && sparseMap[sparsePosition].spineIndex == i)
          spineEntry.tocIndex = static_cast<int16_t>(sparseMap[sparsePosition].tocIndex);
      } else if (useDenseMap) {
        spineEntry.tocIndex = denseMap[i];
      }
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
        const std::string path = FsHelpers::normalisePath(spineEntry.href);
        if (!zip.getInflatedFileSize(path.c_str(), &itemSize)) {
          LOG_ERR("BMC", "Could not get size for spine item: %s", path.c_str());
          return failBuild();
        }
      }

      cumSize += itemSize;
      spineEntry.cumulativeSize = cumSize;
      writeSpineEntryTo(bookOut, spineEntry);
    }
    if (isZip && !zip.close()) return failBuild();
  }

  // Rebuild only after ZIP size scratch is gone; no index overlaps decompression.
  tocHref.reserve(maxTocHref);
  if (!prepareHrefIndex()) return failBuild();
  if (!tocIn.seek(0)) return failBuild();
  for (int i = 0; i < tocCount; i++) {
    int16_t spineIndex = -1;
    if (!readTocRecord(tocIn, tocFileSize, &tocHref, nullptr, &bookOut) || !resolveSpine(tocHref, spineIndex))
      return failBuild();
    serialization::writePod(bookOut, spineIndex);
  }
  // Release optional lookup memory before flushing and publishing the cache.
  hrefIndex.reset();
  std::string{}.swap(tocHref);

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

  // Resolve after the TOC inflater and parser have released their memory.
  const int16_t spineIndex = -1;

  // Compose the title to NFC at index time so the cache stores precomposed glyphs;
  // device fonts have no combining-mark positioning, so NFD titles render broken.
  const TocEntry entry(normalizeTocTitle(title, true), href, anchor, level, spineIndex);
  if (passOut) {
    writeTocEntryTo(*passOut, entry);
  } else {
    writeTocEntry(tocFile, entry);
  }
  tocCount++;
}

/* ============= READING / LOADING FUNCTIONS ================ */

bool BookMetadataCache::readProgressSnapshot(const std::string& cachePath, const int spineIndex,
                                             ProgressSnapshot& out) {
  HalStorage::ExclusiveStorage storage;
  HalFile file;
  if (!Storage.openFileForRead("BMC", cachePath + bookBinFile, file)) return false;
  const size_t fileSize = file.size();
  uint8_t version = 0;
  uint32_t lutOffset = 0;
  uint16_t spineCount = 0, tocCount = 0;
  if (!serialization::tryReadPod(file, version) || version != BOOK_CACHE_VERSION ||
      !serialization::tryReadPod(file, lutOffset) || !serialization::tryReadPod(file, spineCount) ||
      !serialization::tryReadPod(file, tocCount) || !spineCount || spineIndex < 0 || spineIndex > spineCount ||
      lutOffset > fileSize)
    return false;

  // Skip the five length-prefixed metadata fields without allocating them.
  for (int i = 0; i < 5; ++i) {
    uint32_t length = 0;
    if (file.position() > lutOffset || lutOffset - file.position() < sizeof(length) ||
        !serialization::tryReadPod(file, length) || length > lutOffset - file.position() ||
        (length && !file.seek(file.position() + length)))
      return false;
  }
  if (file.position() != lutOffset) return false;
  const uint64_t spineStart =
      static_cast<uint64_t>(lutOffset) + (static_cast<uint64_t>(spineCount) + tocCount) * sizeof(uint32_t);
  if (spineStart > fileSize || spineCount > (fileSize - spineStart) / (sizeof(uint32_t) * 2 + sizeof(int16_t)))
    return false;

  const auto readCumulative = [&](uint16_t index, uint32_t& result) {
    const uint64_t lutPos = static_cast<uint64_t>(lutOffset) + static_cast<uint64_t>(index) * sizeof(uint32_t);
    uint32_t start = 0, end = 0, length = 0;
    if (!file.seek(static_cast<size_t>(lutPos)) || !serialization::tryReadPod(file, start)) return false;
    if (index + 1 < spineCount || tocCount) {
      if (!serialization::tryReadPod(file, end)) return false;
    } else {
      if (fileSize > UINT32_MAX) return false;
      end = static_cast<uint32_t>(fileSize);
    }
    if (start < spineStart || (index == 0 && start != spineStart) || end > fileSize || end < start ||
        end - start < sizeof(uint32_t) * 2 + sizeof(int16_t) || !file.seek(start) ||
        !serialization::tryReadPod(file, length) || length != end - start - sizeof(uint32_t) * 2 - sizeof(int16_t) ||
        !file.seek(static_cast<size_t>(start) + sizeof(uint32_t) + length) || !serialization::tryReadPod(file, result))
      return false;
    int16_t tocIndex = 0;
    return serialization::tryReadPod(file, tocIndex);
  };

  ProgressSnapshot result{};
  result.spineCount = spineCount;
  if (!readCumulative(spineCount - 1, result.total) || !result.total) return false;
  if (spineIndex == spineCount) {
    result.previous = result.current = result.total;
  } else {
    if (spineIndex > 0 && !readCumulative(static_cast<uint16_t>(spineIndex - 1), result.previous)) return false;
    if (spineIndex == spineCount - 1) {
      result.current = result.total;
    } else if (!readCumulative(static_cast<uint16_t>(spineIndex), result.current)) {
      return false;
    }
    if (result.previous > result.current || result.current > result.total) return false;
  }
  if (!file.close()) return false;
  out = result;
  return true;
}

BookMetadataCache::LoadResult BookMetadataCache::load() {
  loaded = false;
  windowFirst = -1;
  windowStartCount = 0;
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
      !serialization::tryReadString(bookFile, coreMetadata.title, fileSize) ||
      !serialization::tryReadString(bookFile, coreMetadata.author, fileSize) ||
      !serialization::tryReadString(bookFile, coreMetadata.language, fileSize) ||
      !serialization::tryReadString(bookFile, coreMetadata.coverItemHref, fileSize) ||
      !serialization::tryReadString(bookFile, coreMetadata.textReferenceHref, fileSize))
    return unavailable();

  // Spine entries follow the LUTs in index order; keep every SIZE_WINDOW-th cumulative size.
  const uint32_t lutSize = (static_cast<uint32_t>(spineCount) + tocCount) * sizeof(uint32_t);
  if (bookFile.position() > lutOffset || lutOffset > fileSize || lutSize > fileSize - lutOffset ||
      !bookFile.seek(static_cast<size_t>(lutOffset) + lutSize))
    return unavailable();
  const size_t spineStart = static_cast<size_t>(lutOffset) + lutSize;
  constexpr size_t minSpineEntryBytes = sizeof(uint32_t) * 2 + sizeof(int16_t);
  if (spineCount > (fileSize - spineStart) / minSpineEntryBytes) return unavailable();
  const uint16_t neededWindows = (spineCount + SIZE_WINDOW - 1) / SIZE_WINDOW;
  if (neededWindows > windowStartCapacity) {
    windowStarts.reset();
    windowStartCapacity = 0;
    windowStarts = makeUniqueNoThrow<uint32_t[]>(neededWindows);
    if (!windowStarts) {
      LOG_ERR("BMC", "Could not allocate chapter size windows");
      return unavailable();
    }
    windowStartCapacity = neededWindows;
  }
  for (uint16_t i = 0; i < spineCount; i++) {
    if (i % SIZE_WINDOW == 0) windowStarts[windowStartCount++] = bookSize;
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
  const auto begin = windowStarts.get();
  const auto next = std::lower_bound(begin + 1, begin + windowStartCount, size);
  const int first = static_cast<int>(next - begin - 1) * SIZE_WINDOW;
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
  return normalizeTocTitle(std::move(title));
}

BookMetadataCache::SpineEntry BookMetadataCache::readSpineEntry(HalFile& file) const {
  return readSpineEntryFrom(file);
}

BookMetadataCache::TocEntry BookMetadataCache::readTocEntry(HalFile& file) const { return readTocEntryFrom(file); }
