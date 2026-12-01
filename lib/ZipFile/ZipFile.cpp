#include "ZipFile.h"

#include <BufferedFile.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <InflateStream.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_rom_crc.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>

struct ZipInflateCtx {
  HalFile* file = nullptr;
  size_t fileRemaining = 0;
  uint8_t* readBuf = nullptr;
  size_t readBufSize = 0;
};

namespace {
std::mutex spillIndexMutex;
constexpr uint16_t ZIP_METHOD_STORED = 0;
constexpr uint16_t ZIP_METHOD_DEFLATED = 8;
// Central directory header excluding the filename, extra field, and comment.
constexpr size_t CENTRAL_HEADER_BYTES = 46;
constexpr uint32_t CENTRAL_HEADER_SIGNATURE = 0x02014b50;
constexpr uint32_t CENTRAL_DIGITAL_SIGNATURE = 0x05054b50;

uint16_t readLe16(const uint8_t* bytes) {
  uint16_t value;
  // memcpy to avoid unaligned access issues
  memcpy(&value, bytes, sizeof(value));
  return value;
}

uint32_t readLe32(const uint8_t* bytes) {
  uint32_t value;
  memcpy(&value, bytes, sizeof(value));
  return value;
}

// Read directory records sequentially, retaining the bytes between headers.
// Large names and extra fields can still be skipped without reading them.
template <size_t BufferSize>
class CentralDirectoryReader {
 public:
  static constexpr size_t BUFFER_SIZE = BufferSize;

  CentralDirectoryReader(HalFile& file, size_t start, size_t end)
      : file(file), pos(start), end(end), filePos(file.position()) {}

  const uint8_t* header(bool previousRecordWasLarge, bool exactRead = false) {
    if (!ensure(CENTRAL_HEADER_BYTES, previousRecordWasLarge, exactRead)) return nullptr;
    const uint8_t* result = buffer + offset;
    advance(CENTRAL_HEADER_BYTES);
    return result;
  }

  // Read a modest prefix for sparse long records, avoiding separate tiny
  // reads for the fixed header and a short member name.
  const uint8_t* headerWithPrefix(size_t prefix) {
    if (pos > end || end - pos < CENTRAL_HEADER_BYTES) return nullptr;
    const size_t wanted = std::min(prefix, end - pos);
    if (!ensure(wanted, false, true)) return nullptr;
    const uint8_t* result = buffer + offset;
    advance(CENTRAL_HEADER_BYTES);
    return result;
  }

  const uint8_t* name(size_t length, bool exactRead) {
    if (!ensure(length, false, exactRead)) return nullptr;
    const auto* result = buffer + offset;
    advance(length);
    return result;
  }

  bool compareName(const char* name, size_t length, bool& matches) {
    matches = true;
    while (length) {
      if (!ensure(1)) return false;
      const size_t chunk = std::min(length, filled - offset);
      if (memcmp(buffer + offset, name, chunk) != 0) matches = false;
      name += chunk;
      length -= chunk;
      advance(chunk);
    }
    return true;
  }

  void advance(size_t count) {
    pos += count;
    if (count <= filled - offset) {
      offset += count;
    } else {
      offset = filled = 0;
    }
  }

 private:
  bool ensure(size_t count, bool previousRecordWasLarge = false, bool exactRead = false) {
    const size_t remaining = filled - offset;
    if (remaining >= count) return true;
    if (count > sizeof(buffer) || pos > end || count > end - pos) return false;
    if (remaining) memmove(buffer, buffer + offset, remaining);
    const size_t readPos = pos + remaining;
    // Avoid prefetching unused fields after a large record caused a seek.
    const bool sparse = exactRead || (previousRecordWasLarge && readPos > filePos);
    const size_t capacity = sparse ? count - remaining : sizeof(buffer) - remaining;
    const size_t readSize = std::min(capacity, end - readPos);
    if (filePos != readPos && !file.seek(readPos)) return false;
    if (file.read(buffer + remaining, readSize) != static_cast<int>(readSize)) return false;
    filePos = readPos + readSize;
    offset = 0;
    filled = remaining + readSize;
    return filled >= count;
  }

  HalFile& file;
  size_t pos;
  const size_t end;
  size_t filePos;
  size_t offset = 0;
  size_t filled = 0;
  uint8_t buffer[BUFFER_SIZE];
};

// RAII zip: opens the zip if not already open, closes on destruction only if
// it performed the open.  Removes the wasOpen/close boilerplate from every method.
class ScopedOpenClose final {
 public:
  [[nodiscard]] explicit ScopedOpenClose(ZipFile& zf) : zf(zf), needsClose(!zf.isOpen()) {
    if (needsClose) ok = zf.open();
  }
  ~ScopedOpenClose() {
    if (needsClose && ok) zf.close();
  }
  ScopedOpenClose(const ScopedOpenClose&) = delete;
  ScopedOpenClose& operator=(const ScopedOpenClose&) = delete;
  ScopedOpenClose(ScopedOpenClose&&) = delete;
  ScopedOpenClose& operator=(ScopedOpenClose&&) = delete;
  explicit operator bool() const { return ok || !needsClose; }

 private:
  ZipFile& zf;
  bool needsClose = false;
  bool ok = true;  // true when zip was already open (no open() call needed)
};

size_t zipFillCallback(void* vctx, const uint8_t** data) {
  auto* ctx = static_cast<ZipInflateCtx*>(vctx);
  if (ctx->fileRemaining == 0) return 0;

  const size_t toRead = ctx->fileRemaining < ctx->readBufSize ? ctx->fileRemaining : ctx->readBufSize;
  const int result = ctx->file->read(ctx->readBuf, toRead);
  // HalFile::read() returns a negative int on error. Treat it as end-of-stream
  // rather than letting the negative-to-size_t conversion underflow fileRemaining
  // and report a huge bytesRead, which would have the inflate library read past
  // the end of readBuf.
  if (result < 0) {
    LOG_ERR("ZIP", "Failed to read compressed data: %d", result);
    return 0;
  }
  const size_t bytesRead = static_cast<size_t>(result);
  ctx->fileRemaining -= bytesRead;

  *data = ctx->readBuf;
  return bytesRead;
}
}  // namespace

bool ZipFile::loadFileStatSlim(const char* filename, FileStatSlim* fileStat) {
  if (lastLookupValid && lastLookupName == filename) {
    *fileStat = lastLookup;
    return true;
  }

  const ScopedOpenClose zip{*this};
  if (!zip) return false;

  if (!loadZipDetails()) return false;
  if (sizeIndex && sizeIndex->ready) {
    bool unavailable = false;
    if (loadIndexedSize(filename, fileStat, unavailable)) return true;
    if (!unavailable) return false;
    disableSizeIndex();
  }

  // Phase 1: Try scanning from cursor position first
  const uint32_t startPos = lastCentralDirPosValid ? lastCentralDirPos : zipDetails.centralDirOffset;
  const uint64_t dirEnd = static_cast<uint64_t>(zipDetails.centralDirOffset) + zipDetails.centralDirSize;
  if (dirEnd > UINT32_MAX || startPos < zipDetails.centralDirOffset || startPos > dirEnd) return false;
  uint32_t entryStart = startPos;
  bool wrapped = false;
  if (!file.seek(entryStart)) return false;

  const size_t targetLen = strlen(filename);
  uint8_t header[CENTRAL_HEADER_BYTES];
  char itemName[256];
  size_t inspected = 0;

  while (true) {
    if (wrapped && entryStart >= startPos) break;
    if (entryStart == dirEnd) {
      if (wrapped || startPos == zipDetails.centralDirOffset) break;
      entryStart = zipDetails.centralDirOffset;
      if (!file.seek(entryStart)) return false;
      wrapped = true;
      continue;
    }
    if (entryStart > dirEnd || dirEnd - entryStart < 6) return false;
    if (sizeIndex && !sizeIndex->disabled && inspected++ >= 32) {
      bool unavailable = false;
      if (!buildSizeIndex(unavailable)) {
        if (!unavailable) return false;
        disableSizeIndex();
        if (!file.seek(entryStart)) return false;
        continue;
      }
      if (loadIndexedSize(filename, fileStat, unavailable)) return true;
      if (!unavailable) return false;
      disableSizeIndex();
      if (!file.seek(entryStart)) return false;
      continue;
    }
    const size_t headerBytes = std::min<uint64_t>(sizeof(header), dirEnd - entryStart);
    if (file.read(header, headerBytes) != static_cast<int>(headerBytes)) return false;
    const uint32_t signature = readLe32(header);
    if (signature == CENTRAL_DIGITAL_SIGNATURE) {
      if (static_cast<uint64_t>(entryStart) + 6 + readLe16(header + 4) != dirEnd) return false;
      if (wrapped || startPos == zipDetails.centralDirOffset) break;
      entryStart = zipDetails.centralDirOffset;
      if (!file.seek(entryStart)) return false;
      wrapped = true;
      continue;
    }
    if (headerBytes != sizeof(header) || signature != CENTRAL_HEADER_SIGNATURE) return false;

    const uint16_t nameLen = readLe16(header + 28);
    const uint16_t extraLen = readLe16(header + 30);
    const uint16_t commentLen = readLe16(header + 32);
    // skip name, extra field + comment
    const uint64_t next = static_cast<uint64_t>(entryStart) + sizeof(header) + nameLen + extraLen + commentLen;
    if (next > dirEnd || next > UINT32_MAX) return false;
    const uint32_t nextEntry = static_cast<uint32_t>(next);

    // Skip names that are too long or cannot match by length
    if (nameLen == targetLen && nameLen < sizeof(itemName)) {
      const int nameRead = file.read(itemName, nameLen);
      if (nameRead != static_cast<int>(nameLen)) {
        LOG_ERR("ZIP", "Failed to read entry name for %s: expected %u bytes, got %d", filename,
                static_cast<unsigned int>(nameLen), nameRead);
        return false;
      }
      if (memcmp(itemName, filename, nameLen) == 0) {
        // Found it! Update cursor to next entry
        fileStat->method = readLe16(header + 10);
        fileStat->compressedSize = readLe32(header + 20);
        fileStat->uncompressedSize = readLe32(header + 24);
        fileStat->localHeaderOffset = readLe32(header + 42);
        lastCentralDirPos = nextEntry;
        lastCentralDirPosValid = true;
        lastLookupName.assign(filename, nameLen);
        lastLookup = *fileStat;
        lastLookupValid = true;
        return true;
      }
    }

    entryStart = nextEntry;
    if (!file.seek(entryStart)) return false;
  }

  return false;
}

bool ZipFile::readIndexedHeader(const uint32_t offset, uint16_t& nameLength, uint32_t& next, FileStatSlim& stat) {
  const uint64_t dirEnd = static_cast<uint64_t>(zipDetails.centralDirOffset) + zipDetails.centralDirSize;
  if (offset < zipDetails.centralDirOffset || offset > dirEnd || dirEnd - offset < CENTRAL_HEADER_BYTES ||
      !file.seek(offset))
    return false;
  uint8_t header[CENTRAL_HEADER_BYTES];
  if (file.read(header, sizeof(header)) != static_cast<int>(sizeof(header)) ||
      readLe32(header) != CENTRAL_HEADER_SIGNATURE)
    return false;
  nameLength = readLe16(header + 28);
  const uint64_t end =
      static_cast<uint64_t>(offset) + sizeof(header) + nameLength + readLe16(header + 30) + readLe16(header + 32);
  if (end > dirEnd || end > UINT32_MAX) return false;
  next = static_cast<uint32_t>(end);
  stat = {readLe16(header + 10), readLe32(header + 20), readLe32(header + 24), readLe32(header + 42)};
  return true;
}

bool ZipFile::compareIndexedName(uint32_t offset, const char* name, size_t length, int& order, FileStatSlim* statOut,
                                 uint32_t* nextOut) {
  uint16_t storedLength = 0;
  uint32_t next = 0;
  FileStatSlim stat{};
  if (!readIndexedHeader(offset, storedLength, next, stat)) return false;
  if (statOut) *statOut = stat;
  if (nextOut) *nextOut = next;
  uint8_t buffer[64];
  const size_t common = std::min<size_t>(storedLength, length);
  for (size_t pos = 0; pos < common;) {
    const size_t amount = std::min(sizeof(buffer), common - pos);
    if (file.read(buffer, amount) != static_cast<int>(amount)) return false;
    const int result = memcmp(buffer, name + pos, amount);
    if (result != 0) {
      order = result < 0 ? -1 : 1;
      return true;
    }
    pos += amount;
  }
  order = storedLength < length ? -1 : (storedLength > length ? 1 : 0);
  return true;
}

bool ZipFile::compareIndexedNames(uint32_t left, uint32_t right, int& order) {
  uint16_t leftLength = 0, rightLength = 0;
  uint32_t next = 0;
  FileStatSlim stat{};
  if (!readIndexedHeader(left, leftLength, next, stat) || !readIndexedHeader(right, rightLength, next, stat))
    return false;
  uint8_t a[32], b[32];
  const size_t common = std::min(leftLength, rightLength);
  for (size_t pos = 0; pos < common;) {
    const size_t amount = std::min(sizeof(a), common - pos);
    if (!file.seek(static_cast<size_t>(left) + CENTRAL_HEADER_BYTES + pos) ||
        file.read(a, amount) != static_cast<int>(amount) ||
        !file.seek(static_cast<size_t>(right) + CENTRAL_HEADER_BYTES + pos) ||
        file.read(b, amount) != static_cast<int>(amount))
      return false;
    const int result = memcmp(a, b, amount);
    if (result != 0) {
      order = result < 0 ? -1 : 1;
      return true;
    }
    pos += amount;
  }
  order = leftLength < rightLength ? -1 : (leftLength > rightLength ? 1 : 0);
  return true;
}

bool ZipFile::buildSizeIndex(bool& unavailable) {
  auto& index = *sizeIndex;
  unavailable = false;
  constexpr size_t headroom = 16 * 1024;
  index.spill.reset();
  if (index.spillLock.owns_lock()) index.spillLock.unlock();
  for (auto& slab : index.slabs) slab.reset();
  index.count = 0;
  index.directoryStart = zipDetails.centralDirOffset;
  const size_t needed = (zipDetails.totalEntries + SizeIndex::SLAB_SIZE - 1) / SizeIndex::SLAB_SIZE;
  const size_t slabBytes = SizeIndex::SLAB_SIZE * 6;
  bool useSpill = needed > SizeIndex::MAX_SLABS || needed * slabBytes > SizeIndex::MAX_BYTES ||
                  zipDetails.centralDirSize > (1u << 24);
  for (size_t i = 0; !useSpill && i < needed; ++i) {
    const auto heap = HalMemory::getInternalHeap();
    if (heap.freeBytes < headroom + slabBytes || heap.largestBlockBytes < headroom + slabBytes) {
      useSpill = true;
      break;
    }
    index.slabs[i] = makeUniqueNoThrow<uint8_t[]>(slabBytes);
    if (!index.slabs[i]) useSpill = true;
  }
  std::unique_ptr<ZipFile> compareZip;
  struct SpillCompareContext {
    ZipFile* zip;
    bool sourceError = false;
  } compareContext{};
  if (useSpill) {
    for (auto& slab : index.slabs) slab.reset();
    const auto heap = HalMemory::getInternalHeap();
    if (heap.freeBytes < headroom || heap.largestBlockBytes < 8 * 1024) {
      unavailable = true;
      return false;
    }
    compareZip = makeUniqueNoThrow<ZipFile>(filePath);
    if (!index.scratchDirectory || !compareZip || !compareZip->open()) {
      unavailable = true;
      return false;
    }
    if (!compareZip->loadZipDetails()) return false;
    compareContext.zip = compareZip.get();
    index.spillLock = std::unique_lock<std::mutex>(spillIndexMutex);
    bool foundPaths = false;
    std::string selected[2];
    for (unsigned i = 0; i < 64; ++i) {
      const auto prefix = *index.scratchDirectory + "/zip-index-" + std::to_string(i);
      index.spillPaths[0] = prefix + ".a.tmp";
      index.spillPaths[1] = prefix + ".b.tmp";
      if (!SpillIndex::removeStale(index.spillPaths[0].c_str()) ||
          !SpillIndex::removeStale(index.spillPaths[1].c_str())) {
        unavailable = true;
        return false;
      }
      if (!foundPaths && !Storage.exists(index.spillPaths[0].c_str()) && !Storage.exists(index.spillPaths[1].c_str())) {
        selected[0] = index.spillPaths[0];
        selected[1] = index.spillPaths[1];
        foundPaths = true;
      }
    }
    if (!foundPaths) {
      unavailable = true;
      return false;
    }
    index.spillPaths[0] = std::move(selected[0]);
    index.spillPaths[1] = std::move(selected[1]);
    index.spill = makeUniqueNoThrow<SpillIndex>(
        index.spillPaths[0].c_str(), index.spillPaths[1].c_str(),
        [](void* context, const SpillIndex::Record& a, const SpillIndex::Record& b, int& order) {
          auto& state = *static_cast<SpillCompareContext*>(context);
          if (!state.zip->compareIndexedNames(a.offset, b.offset, order)) {
            state.sourceError = true;
            return false;
          }
          if (order == 0) order = a.offset < b.offset ? -1 : (a.offset > b.offset ? 1 : 0);
          return true;
        },
        &compareContext);
    if (!index.spill) {
      unavailable = true;
      return false;
    }
  }
  const uint64_t dirEnd = static_cast<uint64_t>(zipDetails.centralDirOffset) + zipDetails.centralDirSize;
  if (dirEnd > file.size() || dirEnd > UINT32_MAX || !file.seek(zipDetails.centralDirOffset)) return false;
  {
    serialization::BufferedFileReader directory(file, 4096);
    uint8_t header[CENTRAL_HEADER_BYTES], name[64];
    for (uint32_t i = 0; i < zipDetails.totalEntries; ++i) {
      const size_t offset = directory.position();
      if (offset > dirEnd || dirEnd - offset < sizeof(header) ||
          directory.read(header, sizeof(header)) != sizeof(header) || readLe32(header) != CENTRAL_HEADER_SIGNATURE)
        return false;
      const uint16_t length = readLe16(header + 28);
      const uint64_t next =
          static_cast<uint64_t>(offset) + sizeof(header) + length + readLe16(header + 30) + readLe16(header + 32);
      if (next > dirEnd) return false;
      if (length < 256) {
        uint32_t hash = 2166136261u;
        for (size_t pos = 0; pos < length;) {
          const size_t amount = std::min(sizeof(name), static_cast<size_t>(length) - pos);
          if (directory.read(name, amount) != amount) return false;
          for (size_t j = 0; j < amount; ++j) hash = (hash ^ name[j]) * 16777619u;
          pos += amount;
        }
        hash &= 0x00ffffffu;
        if (useSpill) {
          if (!index.spill->append({hash, static_cast<uint32_t>(offset)})) {
            unavailable = !compareContext.sourceError;
            return false;
          }
        } else {
          index.set(index.count, {hash, static_cast<uint32_t>(offset)});
        }
        ++index.count;
      }
      if (!directory.seek(static_cast<size_t>(next))) return false;
    }
  }
  if (useSpill) {
    if (!index.spill->finish()) {
      unavailable = !compareContext.sourceError;
      return false;
    }
    if (!compareZip->close()) return false;
    index.ready = true;
    return true;
  }
  const auto less = [&](size_t left, size_t right, bool& result) {
    const uint32_t leftHash = index.hashAt(left), rightHash = index.hashAt(right);
    if (leftHash != rightHash) {
      result = leftHash < rightHash;
      return true;
    }
    const auto a = index.at(left), b = index.at(right);
    int order = 0;
    if (!compareIndexedNames(a.offset, b.offset, order)) return false;
    result = order < 0 || (order == 0 && a.offset < b.offset);
    return true;
  };
  const auto sift = [&](size_t root, size_t end) {
    while (root < end / 2) {
      size_t child = root * 2 + 1;
      bool before = false;
      if (child + 1 < end) {
        if (!less(child, child + 1, before)) return false;
        if (before) ++child;
      }
      if (!less(root, child, before)) return false;
      if (!before) break;
      index.swap(root, child);
      root = child;
    }
    return true;
  };
  for (size_t i = index.count / 2; i > 0;)
    if (!sift(--i, index.count)) return false;
  for (size_t end = index.count; end > 1;) {
    index.swap(0, --end);
    if (!sift(0, end)) return false;
  }
  index.ready = true;
  return true;
}

void ZipFile::disableSizeIndex() {
  sizeIndex->spill.reset();
  if (sizeIndex->spillLock.owns_lock()) sizeIndex->spillLock.unlock();
  for (auto& slab : sizeIndex->slabs) slab.reset();
  sizeIndex->count = 0;
  sizeIndex->ready = false;
  sizeIndex->disabled = true;
}

bool ZipFile::loadIndexedSize(const char* filename, FileStatSlim* fileStat, bool& unavailable) {
  unavailable = false;
  const size_t length = strlen(filename);
  if (length >= 256) return false;
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < length; ++i) hash = (hash ^ static_cast<uint8_t>(filename[i])) * 16777619u;
  const auto& index = *sizeIndex;
  const auto get = [&](size_t position, SizeIndex::Entry& entry, size_t probeNode = SIZE_MAX) {
    if (index.get(position, entry, probeNode)) return true;
    unavailable = true;
    return false;
  };
  hash &= 0x00ffffffu;
  size_t first = 0, end = index.count, node = 0;
  SizeIndex::Entry firstEntry{};
  bool haveFirst = false;
  while (first < end) {
    const size_t mid = first + (end - first) / 2;
    uint32_t entryHash = 0;
    SizeIndex::Entry entry{};
    if (index.spill) {
      if (!get(mid, entry, node)) return false;
      entryHash = entry.hash;
    } else if (!index.getHash(mid, entryHash, node)) {
      return false;
    }
    if (entryHash < hash) {
      first = mid + 1;
      node = node * 2 + 2;
    } else {
      end = mid;
      node = node * 2 + 1;
      if (index.spill) {
        firstEntry = entry;
        haveFirst = true;
      }
    }
  }
  SizeIndex::Entry following{};
  if (first >= index.count || (!haveFirst && !get(first, firstEntry)) || firstEntry.hash != hash) return false;
  if (!firstEntry.uniqueHash && first + 1 < index.count && !get(first + 1, following)) return false;
  if (firstEntry.uniqueHash || first + 1 == index.count || following.hash != hash) {
    int order = 0;
    uint32_t next = 0;
    if (!compareIndexedName(firstEntry.offset, filename, length, order, fileStat, &next) || order != 0) return false;
    lastCentralDirPos = next;
    lastCentralDirPosValid = true;
    lastLookupName.assign(filename, length);
    lastLookup = *fileStat;
    lastLookupValid = true;
    return true;
  }
  const auto lowerBound = [&](uint32_t cursor, size_t& result) {
    size_t lo = 0, hi = index.count, probeNode = 0;
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      SizeIndex::Entry entry{};
      if (!get(mid, entry, probeNode)) return false;
      bool before = entry.hash < hash;
      if (entry.hash == hash) {
        int order = 0;
        if (!compareIndexedName(entry.offset, filename, length, order)) return false;
        before = order < 0 || (order == 0 && entry.offset < cursor);
      }
      if (before) {
        lo = mid + 1;
        probeNode = probeNode * 2 + 2;
      } else {
        hi = mid;
        probeNode = probeNode * 2 + 1;
      }
    }
    result = lo;
    return true;
  };
  const auto matchAt = [&](size_t position, bool& match) {
    match = false;
    if (position >= index.count) return true;
    SizeIndex::Entry entry{};
    if (!get(position, entry)) return false;
    if (entry.hash != hash) return true;
    int order = 0;
    if (!compareIndexedName(entry.offset, filename, length, order)) return false;
    match = order == 0;
    return true;
  };
  const uint32_t cursor = lastCentralDirPosValid ? lastCentralDirPos : zipDetails.centralDirOffset;
  size_t position = 0;
  bool match = false;
  if (!lowerBound(cursor, position) || !matchAt(position, match)) return false;
  if (!match && (!lowerBound(0, position) || !matchAt(position, match))) return false;
  if (!match) return false;
  uint16_t storedLength = 0;
  uint32_t next = 0;
  SizeIndex::Entry selected{};
  if (!get(position, selected) || !readIndexedHeader(selected.offset, storedLength, next, *fileStat)) return false;
  lastCentralDirPos = next;
  lastCentralDirPosValid = true;
  lastLookupName.assign(filename, length);
  lastLookup = *fileStat;
  lastLookupValid = true;
  return true;
}

bool ZipFile::getContentIdentity(const char* filename, uint32_t& crc, uint32_t& size, void (*yield)(void*),
                                 void* yieldContext) {
  const ScopedOpenClose zip{*this};
  if (!zip || !loadZipDetails()) return false;
  const uint64_t end = static_cast<uint64_t>(zipDetails.centralDirOffset) + zipDetails.centralDirSize;
  if (end > file.size()) return false;
  uint64_t pos = zipDetails.centralDirOffset;
  const size_t wantedLen = strlen(filename);
  CentralDirectoryReader<112> reader(file, static_cast<size_t>(pos), static_cast<size_t>(end));
  bool found = false;
  bool previousRecordWasLarge = false;
  for (uint16_t i = 0; i < zipDetails.totalEntries; ++i) {
    if (yield) yield(yieldContext);
    const uint8_t* header = reader.header(previousRecordWasLarge);
    if (!header || readLe32(header) != CENTRAL_HEADER_SIGNATURE) return false;
    const uint16_t nameLen = readLe16(header + 28);
    const uint16_t extraLen = readLe16(header + 30);
    const uint16_t commentLen = readLe16(header + 32);
    const uint64_t next = pos + CENTRAL_HEADER_BYTES + nameLen + extraLen + commentLen;
    if (next > end) return false;
    if (nameLen == wantedLen) {
      const uint32_t entryCrc = readLe32(header + 16);
      const uint32_t entrySize = readLe32(header + 24);
      bool matches = false;
      if (!reader.compareName(filename, nameLen, matches)) return false;
      if (matches) {
        if (found) return false;
        crc = entryCrc;
        size = entrySize;
        found = true;
      }
    } else {
      reader.advance(nameLen);
    }
    reader.advance(static_cast<size_t>(extraLen) + commentLen);
    previousRecordWasLarge = next - pos >= decltype(reader)::BUFFER_SIZE;
    pos = next;
  }
  return found;
}

namespace {
constexpr size_t PROBE_BUFFER_BYTES = 256;
constexpr uint32_t ZIP_END_SIGNATURE = 0x06054b50;
constexpr uint32_t ZIP64_END_SIGNATURE = 0x06064b50;
constexpr uint32_t ZIP64_LOCATOR_SIGNATURE = 0x07064b50;

uint64_t readProbeLe64(const uint8_t* bytes) {
  return uint64_t(readLe32(bytes)) | (uint64_t(readLe32(bytes + 4)) << 32);
}

bool validProbeName(std::string_view name) {
  if (name.empty() || name.size() > 255 || name.front() == '/' || name.back() == '/') return false;
  size_t start = 0;
  for (size_t i = 0; i <= name.size(); ++i) {
    if (i != name.size() && name[i] != '/') {
      const auto c = static_cast<uint8_t>(name[i]);
      if (c < 0x20 || c == 0x7f || c == '\\') return false;
      continue;
    }
    const auto part = name.substr(start, i - start);
    if (part.empty() || part == "." || part == "..") return false;
    start = i + 1;
  }
  return true;
}

struct ProbeDirectory {
  size_t start = 0;
  size_t end = 0;
  uint64_t entries = 0;
};

// Locate the last EOCD whose comment ends at EOF. The bounded sliding window
// supports the ZIP maximum comment length without a large stack allocation.
bool readProbeDirectory(HalFile& file, uint8_t* buffer, ProbeDirectory& directory) {
  const size_t size = file.size();
  constexpr size_t endSize = 22;
  if (size < endSize) return false;
  if (!file.seek(size - endSize) || file.read(buffer, endSize) != static_cast<int>(endSize)) return false;
  size_t eocd = size - endSize;
  bool found = readLe32(buffer) == ZIP_END_SIGNATURE && readLe16(buffer + 20) == 0;
  if (!found) {
    const size_t limit = size > endSize + UINT16_MAX ? size - endSize - UINT16_MAX : 0;
    size_t windowEnd = size;
    while (true) {
      const size_t start = windowEnd > PROBE_BUFFER_BYTES ? std::max(limit, windowEnd - PROBE_BUFFER_BYTES) : limit;
      const size_t bytes = windowEnd - start;
      if (!file.seek(start) || file.read(buffer, bytes) != static_cast<int>(bytes)) return false;
      if (bytes >= endSize) {
        for (size_t i = bytes - endSize + 1; i-- > 0;) {
          if (readLe32(buffer + i) == ZIP_END_SIGNATURE && start + i + endSize + readLe16(buffer + i + 20) == size) {
            eocd = start + i;
            memmove(buffer, buffer + i, endSize);
            found = true;
            break;
          }
        }
      }
      if (found || start == limit) break;
      windowEnd = start + endSize - 1;
    }
  }
  if (!found || readLe16(buffer + 4) || readLe16(buffer + 6) ||
      readLe16(buffer + 8) != readLe16(buffer + 10)) return false;
  const uint16_t entries16 = readLe16(buffer + 10);
  const uint32_t size32 = readLe32(buffer + 12), start32 = readLe32(buffer + 16);
  uint64_t entries = entries16, centralSize = size32, centralStart = start32;
  uint64_t centralEnd = uint64_t(start32) + size32;
  // Exactly 65,535 entries can be a valid ZIP32 archive. The full scan
  // distinguishes it from an omitted ZIP64 record with a larger count.
  const bool needs64 = size32 == UINT32_MAX || start32 == UINT32_MAX;
  if (needs64 || centralEnd != eocd) {
    constexpr size_t locatorSize = 20, zip64Size = 56;
    if (eocd < locatorSize || !file.seek(eocd - locatorSize) ||
        file.read(buffer, locatorSize) != static_cast<int>(locatorSize) ||
        readLe32(buffer) != ZIP64_LOCATOR_SIGNATURE || readLe32(buffer + 4) != 0 || readLe32(buffer + 16) != 1)
      return false;
    const uint64_t zip64Offset = readProbeLe64(buffer + 8), locatorOffset = eocd - locatorSize;
    if (zip64Offset > SIZE_MAX || zip64Offset > locatorOffset || locatorOffset - zip64Offset < zip64Size ||
        !file.seek(static_cast<size_t>(zip64Offset)) || file.read(buffer, zip64Size) != static_cast<int>(zip64Size) ||
        readLe32(buffer) != ZIP64_END_SIGNATURE || readProbeLe64(buffer + 4) < zip64Size - 12 ||
        readProbeLe64(buffer + 4) != locatorOffset - zip64Offset - 12 ||
        readLe32(buffer + 16) || readLe32(buffer + 20) || readProbeLe64(buffer + 24) != readProbeLe64(buffer + 32))
      return false;
    entries = readProbeLe64(buffer + 32);
    centralSize = readProbeLe64(buffer + 40);
    centralStart = readProbeLe64(buffer + 48);
    if ((entries16 != UINT16_MAX && entries != entries16) || (size32 != UINT32_MAX && centralSize != size32) ||
        (start32 != UINT32_MAX && centralStart != start32) || centralStart > UINT64_MAX - centralSize)
      return false;
    centralEnd = centralStart + centralSize;
    if (centralEnd != zip64Offset) return false;
  }
  if (centralStart > SIZE_MAX || centralEnd > SIZE_MAX || centralEnd > size || entries > centralSize / CENTRAL_HEADER_BYTES)
    return false;
  directory = {static_cast<size_t>(centralStart), static_cast<size_t>(centralEnd), entries};
  return true;
}

struct ProbeWork {
  uint64_t hash = 0;
  ZipFile::MemberResult result{};
};
struct ProbeScratch {
  ProbeWork requests[ZipFile::MAX_PROBE_MEMBERS]{};
  uint8_t buffer[PROBE_BUFFER_BYTES]{};
  std::optional<CentralDirectoryReader<PROBE_BUFFER_BYTES>> reader;
};
}  // namespace

static bool scanProbedMembers(HalFile& source, const std::string_view* names, size_t count,
                              ProbeScratch* scratch, void (*yield)(void*), void* yieldContext) {
  const auto scan = [&]() -> bool {
    ProbeDirectory directory;
    if (!readProbeDirectory(source, scratch->buffer, directory)) return false;
    scratch->reader.emplace(source, directory.start, directory.end);
    auto& reader = *scratch->reader;
    size_t offset = directory.start;
    uint64_t entries = 0;
    bool previousCompact = false, readAhead = false;
    while (offset < directory.end) {
      if (yield) yield(yieldContext);
      if (directory.end - offset < CENTRAL_HEADER_BYTES) {
        uint8_t signature[6];
        if (directory.end - offset < sizeof(signature) || !source.seek(offset) ||
            source.read(signature, sizeof(signature)) != static_cast<int>(sizeof(signature)) ||
            readLe32(signature) != CENTRAL_DIGITAL_SIGNATURE ||
            uint64_t(offset) + sizeof(signature) + readLe16(signature + 4) != directory.end) return false;
        offset = directory.end;
        break;
      }
      const uint8_t* header = previousCompact ? reader.header(false, !readAhead) : reader.headerWithPrefix(64);
      if (!header) return false;
      const uint32_t signature = readLe32(header);
      if (signature == CENTRAL_DIGITAL_SIGNATURE) {
        if (uint64_t(offset) + 6 + readLe16(header + 4) != directory.end) return false;
        offset = directory.end;
        break;
      }
      if (signature != CENTRAL_HEADER_SIGNATURE || ++entries > directory.entries) return false;
      const size_t nameLen = readLe16(header + 28), extraLen = readLe16(header + 30), commentLen = readLe16(header + 32);
      const uint64_t recordSize = CENTRAL_HEADER_BYTES + nameLen + extraLen + commentLen;
      if (recordSize > directory.end - offset) return false;
      const uint32_t crc = readLe32(header + 16);
      const uint16_t flags = readLe16(header + 8), method = readLe16(header + 10);
      const uint32_t compressed32 = readLe32(header + 20), uncompressed32 = readLe32(header + 24);
      const uint16_t disk16 = readLe16(header + 34);
      const uint32_t local32 = readLe32(header + 42);
      const bool compact = recordSize < PROBE_BUFFER_BYTES;
      readAhead = previousCompact && compact;
      previousCompact = compact;
      uint32_t matches = 0;
      bool possibleName = false;
      for (size_t i = 0; i < count; ++i) possibleName |= names[i].size() == nameLen;
      bool haveFirstExtra = false;
      uint16_t firstTag = 0, firstLength = 0;
      if (possibleName) {
        // Batch a matching-length name and the first extra header without
        // reading a potentially large extra payload.
        haveFirstExtra = extraLen >= 4 && nameLen + 4 <= PROBE_BUFFER_BYTES;
        const uint8_t* name = reader.name(nameLen + (haveFirstExtra ? 4 : 0), !readAhead);
        if (!name) return false;
        const uint64_t hash = ZipFile::fnvHash64(reinterpret_cast<const char*>(name), nameLen);
        for (size_t i = 0; i < count; ++i)
          if (names[i].size() == nameLen && scratch->requests[i].hash == hash &&
              memcmp(name, names[i].data(), nameLen) == 0) matches |= uint32_t(1) << i;
        if (haveFirstExtra) {
          firstTag = readLe16(name + nameLen);
          firstLength = readLe16(name + nameLen + 2);
        }
      } else {
        reader.advance(nameLen);
      }
      if (!matches) {
        // Header bounds already prove the next record position; unrelated
        // extra payload cannot change this entry's name or create a match.
        reader.advance(extraLen - (haveFirstExtra ? 4 : 0));
        reader.advance(commentLen);
        offset += static_cast<size_t>(recordSize);
        continue;
      }
      uint64_t uncompressed = uncompressed32, compressed = compressed32, local = local32, disk = disk16;
      bool zip64Seen = false;
      size_t remaining = extraLen;
      while (remaining) {
        if (remaining < 4) return false;
        uint16_t tag = firstTag, length = firstLength;
        if (haveFirstExtra) {
          haveFirstExtra = false;
        } else {
          const uint8_t* field = reader.name(4, true);
          if (!field) return false;
          tag = readLe16(field);
          length = readLe16(field + 2);
        }
        remaining -= 4;
        if (length > remaining) return false;
        size_t used = 0;
        if (tag == 1) {
          if (zip64Seen) return false;
          zip64Seen = true;
          const auto read64 = [&](uint64_t& value) {
            if (length - used < 8) return false;
            const uint8_t* data = reader.name(8, true);
            if (!data) return false;
            value = readProbeLe64(data);
            used += 8;
            return true;
          };
          if ((uncompressed32 == UINT32_MAX && !read64(uncompressed)) ||
              (compressed32 == UINT32_MAX && !read64(compressed)) ||
              (local32 == UINT32_MAX && !read64(local))) return false;
          if (disk16 == UINT16_MAX) {
            if (length - used < 4) return false;
            const uint8_t* data = reader.name(4, true);
            if (!data) return false;
            disk = readLe32(data);
            used += 4;
          }
        }
        reader.advance(length - used);
        remaining -= length;
      }
      if ((uncompressed32 == UINT32_MAX || compressed32 == UINT32_MAX || local32 == UINT32_MAX ||
           disk16 == UINT16_MAX) && !zip64Seen) return false;
      if (disk || local >= directory.start || compressed > directory.start - local) return false;
      for (size_t i = 0; i < count; ++i) {
        if (!(matches & (uint32_t(1) << i))) continue;
        auto& result = scratch->requests[i].result;
        if (result.state == ZipFile::MemberState::Missing)
          result = {ZipFile::MemberState::Found, uncompressed, crc, offset, directory.start, directory.end,
                    local, compressed, flags, method};
        else result = {ZipFile::MemberState::Ambiguous};
      }
      reader.advance(commentLen);
      offset += static_cast<size_t>(recordSize);
    }
    return entries == directory.entries && offset == directory.end;
  };
  return scan();
}

ZipFile::ProbeStatus ZipFile::probeMembers(const std::string_view* names, size_t count, MemberResult* results,
                                           void (*yield)(void*), void* yieldContext) {
  if (!count) return ProbeStatus::Complete;
  if (!names || !results || count > MAX_PROBE_MEMBERS) return ProbeStatus::InvalidRequest;
  for (size_t i = 0; i < count; ++i) if (!validProbeName(names[i])) return ProbeStatus::InvalidRequest;
  auto scratch = makeUniqueNoThrow<ProbeScratch>();
  if (!scratch) return ProbeStatus::Unavailable;
  for (size_t i = 0; i < count; ++i) scratch->requests[i].hash = fnvHash64(names[i].data(), names[i].size());
  HalStorage::ExclusiveStorage storageLock;
  HalFile source;
  if (!Storage.openFileForRead("ZIP", filePath, source)) return ProbeStatus::Unavailable;
  const bool complete = scanProbedMembers(source, names, count, scratch.get(), yield, yieldContext);
  const bool closed = source.close();
  if (!complete || !closed) return ProbeStatus::Unavailable;
  for (size_t i = 0; i < count; ++i) results[i] = scratch->requests[i].result;
  return ProbeStatus::Complete;
}

namespace {
bool readProbeAt(HalFile& source, uint64_t offset, void* data, size_t count) {
  return offset <= SIZE_MAX && count <= INT32_MAX && source.seek(static_cast<size_t>(offset)) &&
         source.read(data, count) == static_cast<int>(count);
}

// Read only the ZIP64 fields required by the 32-bit placeholders, in their
// specified order. All record bounds were checked by the probe; they are
// checked again here because media can fail or change between reads.
bool readProbeSizes(HalFile& source, uint64_t extraOffset, uint16_t extraLength,
                    uint32_t rawUncompressed, uint32_t rawCompressed, uint32_t rawLocal,
                    uint64_t& uncompressed, uint64_t& compressed, uint64_t& local) {
  uncompressed = rawUncompressed; compressed = rawCompressed; local = rawLocal;
  if (rawUncompressed != UINT32_MAX && rawCompressed != UINT32_MAX && rawLocal != UINT32_MAX) return true;
  uint64_t pos = extraOffset;
  size_t remaining = extraLength;
  while (remaining >= 4) {
    uint8_t header[4];
    if (!readProbeAt(source, pos, header, sizeof(header))) return false;
    const uint16_t tag = readLe16(header), size = readLe16(header + 2);
    pos += 4; remaining -= 4;
    if (size > remaining) return false;
    if (tag == 1) {
      size_t consumed = 0;
      const auto read64 = [&](uint64_t& value) {
        if (size - consumed < 8) return false;
        uint8_t bytes[8];
        if (!readProbeAt(source, pos + consumed, bytes, sizeof(bytes))) return false;
        value = readProbeLe64(bytes); consumed += 8; return true;
      };
      return (rawUncompressed != UINT32_MAX || read64(uncompressed)) &&
             (rawCompressed != UINT32_MAX || read64(compressed)) &&
             (rawLocal != UINT32_MAX || read64(local));
    }
    pos += size; remaining -= size;
  }
  return false;
}

class ProbeCrcSink final : public Print {
 public:
  explicit ProbeCrcSink(Print& output) : output_(output) {}
  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* bytes, size_t count) override {
    const size_t written = output_.write(bytes, count);
    if (written > count || written > UINT32_MAX || size_ > UINT64_MAX - written) return 0;
    crc_ = esp_rom_crc32_le(crc_, bytes, static_cast<uint32_t>(written));
    size_ += written;
    return written;
  }
  uint32_t crc() const { return crc_; }
  uint64_t size() const { return size_; }
 private:
  Print& output_;
  uint32_t crc_ = 0;
  uint64_t size_ = 0;
};
}  // namespace

ZipFile::ProbeStatus ZipFile::withProbedMembers(const std::string_view* names, size_t count,
                                               bool (*visit)(void*, MemberSession&), void* context,
                                               void (*yield)(void*), void* yieldContext) {
  if (!count) return ProbeStatus::Complete;
  if (!names || !visit || count > MAX_PROBE_MEMBERS || file) return ProbeStatus::InvalidRequest;
  for (size_t i = 0; i < count; ++i) if (!validProbeName(names[i])) return ProbeStatus::InvalidRequest;
  auto scratch = makeUniqueNoThrow<ProbeScratch>();
  if (!scratch) return ProbeStatus::Unavailable;
  for (size_t i = 0; i < count; ++i) scratch->requests[i].hash = fnvHash64(names[i].data(), names[i].size());
  // Result array is separate because ProbeWork also contains hashes.
  auto staged = makeUniqueNoThrow<MemberResult[]>(count);
  if (!staged) return ProbeStatus::Unavailable;
  HalStorage::ExclusiveStorage storageLock;
  if (!open()) return ProbeStatus::Unavailable;
  bool complete = scanProbedMembers(file, names, count, scratch.get(), yield, yieldContext);
  if (complete) {
    for (size_t i = 0; i < count; ++i) staged[i] = scratch->requests[i].result;
    MemberSession session(*this, names, staged.get(), count, yield, yieldContext);
    complete = visit(context, session) && session.healthy_;
  }
  const bool closed = close();
  return complete && closed ? ProbeStatus::Complete : ProbeStatus::Unavailable;
}

bool ZipFile::MemberSession::read(size_t index, Print& output, size_t chunkSize) {
  if (!healthy_ || index >= count_ || results_[index].state != MemberState::Found || !chunkSize ||
      chunkSize > MAX_PROBED_CHUNK_BYTES || results_[index].uncompressedSize > MAX_PROBED_OUTPUT_BYTES - bytesRead_ ||
      results_[index].compressedSize > MAX_PROBED_INPUT_BYTES - compressedBytesRead_) {
    healthy_ = false;
    return false;
  }
  healthy_ = zip_.readProbedMember(names_[index], results_[index], output, chunkSize, yield_, yieldContext_);
  if (healthy_) {
    bytesRead_ += results_[index].uncompressedSize;
    compressedBytesRead_ += results_[index].compressedSize;
  }
  return healthy_;
}

bool ZipFile::readProbedMember(std::string_view name, const MemberResult& result, Print& output, size_t chunkSize,
                               void (*yield)(void*), void* yieldContext) {
  if (!file || result.state != MemberState::Found || !chunkSize || name.empty() || name.size() > 255 ||
      result.centralOffset < result.centralStart || result.centralOffset > result.centralEnd ||
      result.centralEnd - result.centralOffset < 46 || result.localOffset >= result.centralStart ||
      result.localOffset > UINT32_MAX || result.compressedSize > UINT32_MAX || result.uncompressedSize > UINT32_MAX ||
      (result.flags & 0x41) || (result.method != ZIP_METHOD_STORED && result.method != ZIP_METHOD_DEFLATED))
    return false;
  uint8_t central[46], localHeader[30], entryName[255];
  if (!readProbeAt(file, result.centralOffset, central, sizeof(central)) ||
      readLe32(central) != CENTRAL_HEADER_SIGNATURE || readLe16(central + 8) != result.flags ||
      readLe16(central + 10) != result.method || readLe32(central + 16) != result.crc32 ||
      readLe16(central + 28) != name.size()) return false;
  const uint16_t extra = readLe16(central + 30);
  const uint64_t recordSize = sizeof(central) + name.size() + extra + readLe16(central + 32);
  if (recordSize > result.centralEnd - result.centralOffset) return false;
  if (!readProbeAt(file, result.centralOffset + sizeof(central), entryName, name.size()) ||
      memcmp(entryName, name.data(), name.size()) != 0) return false;
  uint64_t uncompressed, compressed, local;
  if (!readProbeSizes(file, result.centralOffset + sizeof(central) + name.size(), extra,
                      readLe32(central + 24), readLe32(central + 20), readLe32(central + 42),
                      uncompressed, compressed, local) || uncompressed != result.uncompressedSize ||
      compressed != result.compressedSize || local != result.localOffset) return false;
  if (!readProbeAt(file, local, localHeader, sizeof(localHeader)) || readLe32(localHeader) != 0x04034b50 ||
      readLe16(localHeader + 6) != result.flags || readLe16(localHeader + 8) != result.method ||
      readLe16(localHeader + 26) != name.size()) return false;
  const uint16_t localExtra = readLe16(localHeader + 28);
  const uint64_t dataOffset = local + sizeof(localHeader) + name.size() + localExtra;
  if (dataOffset > result.centralStart || compressed > result.centralStart - dataOffset ||
      !readProbeAt(file, local + sizeof(localHeader), entryName, name.size()) ||
      memcmp(entryName, name.data(), name.size()) != 0) return false;
  if (!(result.flags & 8)) {
    uint64_t localUncompressed, localCompressed, unused;
    if (readLe32(localHeader + 14) != result.crc32 ||
        !readProbeSizes(file, local + sizeof(localHeader) + name.size(), localExtra,
                        readLe32(localHeader + 22), readLe32(localHeader + 18), 0,
                        localUncompressed, localCompressed, unused) ||
        localUncompressed != uncompressed || localCompressed != compressed) return false;
  } else {
    // Bit 3 replaces local CRC and sizes with a post-data descriptor. Its
    // signature is optional and its sizes may be 32-bit or ZIP64, even for
    // small members. Validate the complete descriptor in either legal form.
    const uint64_t descriptorOffset = dataOffset + compressed;
    const size_t available = static_cast<size_t>(std::min<uint64_t>(24, result.centralStart - descriptorOffset));
    uint8_t descriptor[24];
    if (available < 12 || !readProbeAt(file, descriptorOffset, descriptor, available)) return false;
    const auto matches = [&](size_t start, bool wide) {
      const size_t size = wide ? 20 : 12;
      if (start > available || size > available - start || readLe32(descriptor + start) != result.crc32) return false;
      const auto readSize = [&](size_t at) -> uint64_t {
        return wide ? readProbeLe64(descriptor + at) : readLe32(descriptor + at);
      };
      return readSize(start + 4) == compressed && readSize(start + (wide ? 12 : 8)) == uncompressed;
    };
    const bool signedDescriptor = readLe32(descriptor) == 0x08074b50;
    if (!matches(0, false) && !matches(0, true) &&
        !(signedDescriptor && (matches(4, false) || matches(4, true)))) return false;
  }
  if (result.method == ZIP_METHOD_STORED && compressed != uncompressed) return false;
  const FileStatSlim stat{result.method, static_cast<uint32_t>(compressed), static_cast<uint32_t>(uncompressed),
                          static_cast<uint32_t>(local)};
  ProbeCrcSink sink(output);
  return readStatToStream(stat, sink, chunkSize, false, true, yield, yieldContext) && sink.size() == uncompressed &&
         sink.crc() == result.crc32;
}

bool ZipFile::scanFileEntries(void* context, void (*visit)(void*, std::string_view, uint32_t, uint32_t)) {
  const ScopedOpenClose zip{*this};
  if (!zip || !loadZipDetails()) return false;

  const uint64_t end = static_cast<uint64_t>(zipDetails.centralDirOffset) + zipDetails.centralDirSize;
  if (end > file.size()) return false;
  uint64_t offset = zipDetails.centralDirOffset;
  CentralDirectoryReader<255> reader(file, static_cast<size_t>(offset), static_cast<size_t>(end));
  bool previousCompact = false;
  bool readAhead = false;
  size_t entries = 0;
  while (end - offset >= CENTRAL_HEADER_BYTES) {
    const auto* header = reader.header(false, !readAhead);
    if (!header) return false;
    if (readLe32(header) != CENTRAL_HEADER_SIGNATURE) break;
    const size_t nameLen = readLe16(header + 28);
    const size_t padding = readLe16(header + 30) + readLe16(header + 32);
    const size_t recordSize = CENTRAL_HEADER_BYTES + nameLen + padding;
    if (recordSize > end - offset) return false;

    // Read ahead for runs of compact entries, not across large padding.
    const bool compact = recordSize < decltype(reader)::BUFFER_SIZE;
    readAhead = previousCompact && compact;
    previousCompact = compact;
    if (nameLen <= decltype(reader)::BUFFER_SIZE) {
      const uint32_t crc = readLe32(header + 16);
      const uint32_t compressedSize = readLe32(header + 20);
      const auto* name = reader.name(nameLen, !readAhead);
      if (!name) return false;
      visit(context, {reinterpret_cast<const char*>(name), nameLen}, crc, compressedSize);
    } else {
      reader.advance(nameLen);
    }
    reader.advance(padding);
    offset += recordSize;
    ++entries;
  }
  // The 16-bit end-record count can saturate on a large directory.
  return entries >= zipDetails.totalEntries;
}

long ZipFile::getDataOffset(const FileStatSlim& fileStat) {
  const ScopedOpenClose zip{*this};
  if (!zip) return -1;

  constexpr auto localHeaderSize = 30;

  uint8_t pLocalHeader[localHeaderSize];
  const uint64_t fileOffset = fileStat.localHeaderOffset;

  if (!file.seek(fileOffset)) {
    LOG_ERR("ZIP", "Failed to seek to local header");
    return -1;
  }
  const int read = file.read(pLocalHeader, localHeaderSize);

  if (read != localHeaderSize) {
    LOG_ERR("ZIP", "Something went wrong reading the local header");
    return -1;
  }

  if (readLe32(pLocalHeader) != 0x04034b50 /* ZIP local file header signature */) {
    LOG_ERR("ZIP", "Not a valid zip file header");
    return -1;
  }

  const uint16_t filenameLength = pLocalHeader[26] + (pLocalHeader[27] << 8);
  const uint16_t extraOffset = pLocalHeader[28] + (pLocalHeader[29] << 8);
  const uint64_t dataOffset = fileOffset + localHeaderSize + filenameLength + extraOffset;
  if (dataOffset > file.size() || dataOffset > static_cast<uint64_t>(std::numeric_limits<long>::max())) return -1;
  return static_cast<long>(dataOffset);
}

bool ZipFile::loadZipDetails() {
  if (zipDetails.isSet) {
    return true;
  }

  const ScopedOpenClose zip{*this};
  if (!zip) return false;

  const size_t fileSize = file.size();
  if (fileSize < 22) {
    LOG_ERR("ZIP", "File too small to be a valid zip");
    return false;  // Minimum EOCD size is 22 bytes
  }

  // An archive without a comment has its EOCD in the final 22 bytes.
  uint8_t footer[22];
  if (!file.seek(fileSize - sizeof(footer)) || file.read(footer, sizeof(footer)) != static_cast<int>(sizeof(footer))) {
    LOG_ERR("ZIP", "Failed to read zip footer");
    return false;
  }
  constexpr uint32_t signature = 0x06054b50;
  if (readLe32(footer) == signature) {
    zipDetails.totalEntries = readLe16(footer + 10);
    zipDetails.centralDirSize = readLe32(footer + 12);
    zipDetails.centralDirOffset = readLe32(footer + 16);
    zipDetails.isSet = true;
    return true;
  }

  // We scan the last 1KB (or the whole file if smaller) for the EOCD signature
  // 0x06054b50 is stored as 0x50, 0x4b, 0x05, 0x06 in little-endian
  const int scanRange = fileSize > 1024 ? 1024 : fileSize;
  const auto buffer = static_cast<uint8_t*>(malloc(scanRange));
  if (!buffer) {
    LOG_ERR("ZIP", "Failed to allocate memory for EOCD scan buffer");
    return false;
  }

  if (!file.seek(fileSize - scanRange) || file.read(buffer, scanRange) != scanRange) {
    LOG_ERR("ZIP", "Failed to read EOCD scan buffer");
    free(buffer);
    return false;
  }

  // Scan backwards for the signature
  int foundOffset = -1;
  for (int i = scanRange - 22; i >= 0; i--) {
    if (readLe32(&buffer[i]) == signature) {
      foundOffset = i;
      break;
    }
  }

  if (foundOffset == -1) {
    LOG_ERR("ZIP", "EOCD signature not found in zip file");
    free(buffer);
    return false;
  }

  // Now extract the values we need from the EOCD record
  // Relative positions within EOCD:
  // Offset 10: Total number of entries (2 bytes)
  // Offset 16: Offset of start of central directory with respect to the starting disk number (4 bytes)
  zipDetails.totalEntries = readLe16(&buffer[foundOffset + 10]);
  zipDetails.centralDirSize = readLe32(&buffer[foundOffset + 12]);
  zipDetails.centralDirOffset = readLe32(&buffer[foundOffset + 16]);
  zipDetails.isSet = true;

  free(buffer);
  return true;
}

bool ZipFile::open() {
  if (!Storage.openFileForRead("ZIP", filePath, file)) {
    return false;
  }
  return true;
}

bool ZipFile::close() {
  bool closed = true;
  if (file) {
    // Explicit close() required: member variable persists beyond function scope
    closed = file.close();
  }
  lastCentralDirPos = 0;
  lastCentralDirPosValid = false;
  // the archive may change before the next open
  lastLookupValid = false;
  if (sizeIndex) {
    sizeIndex->spill.reset();
    if (sizeIndex->spillLock.owns_lock()) sizeIndex->spillLock.unlock();
    for (auto& slab : sizeIndex->slabs) slab.reset();
    sizeIndex->count = 0;
    sizeIndex->ready = false;
    sizeIndex->disabled = false;
    zipDetails.isSet = false;
  }
  return closed;
}

bool ZipFile::getInflatedFileSize(const char* filename, size_t* size) {
  FileStatSlim fileStat = {};
  if (!loadFileStatSlim(filename, &fileStat)) {
    return false;
  }

  *size = static_cast<size_t>(fileStat.uncompressedSize);
  return true;
}

uint8_t* ZipFile::readFileToMemory(const char* filename, size_t* size, const bool trailingNullByte) {
  const ScopedOpenClose zip{*this};
  if (!zip) return nullptr;

  FileStatSlim fileStat = {};
  if (!loadFileStatSlim(filename, &fileStat)) return nullptr;

  const long fileOffset = getDataOffset(fileStat);
  if (fileOffset < 0) return nullptr;

  if (!file.seek(fileOffset)) {
    LOG_ERR("ZIP", "Failed to seek to file data");
    return nullptr;
  }

  const auto deflatedDataSize = fileStat.compressedSize;
  const size_t inflatedDataSize = fileStat.uncompressedSize;
  if (trailingNullByte && inflatedDataSize == std::numeric_limits<size_t>::max()) return nullptr;
  if (fileStat.method == ZIP_METHOD_STORED) {
    const size_t archiveSize = file.size();
    if (static_cast<size_t>(fileOffset) > archiveSize ||
        inflatedDataSize > archiveSize - static_cast<size_t>(fileOffset)) {
      LOG_ERR("ZIP", "Stored file exceeds archive size");
      return nullptr;
    }
  }
  const auto dataSize = trailingNullByte ? inflatedDataSize + 1 : inflatedDataSize;
  const auto data = static_cast<uint8_t*>(malloc(dataSize));
  if (data == nullptr) {
    LOG_ERR("ZIP", "Failed to allocate memory for output buffer (%zu bytes)", dataSize);
    return nullptr;
  }

  if (fileStat.method == ZIP_METHOD_STORED) {
    // no deflation, just read content
    const size_t dataRead = file.read(data, inflatedDataSize);

    if (dataRead != inflatedDataSize) {
      LOG_ERR("ZIP", "Failed to read data");
      free(data);
      return nullptr;
    }

    // Continue out of block with data set
  } else if (fileStat.method == ZIP_METHOD_DEFLATED) {
    auto* fileReadBuffer = static_cast<uint8_t*>(malloc(1024));
    if (!fileReadBuffer) {
      LOG_ERR("ZIP", "Failed to allocate memory for zip file read buffer");
      free(data);
      return nullptr;
    }

    ZipInflateCtx ctx;
    ctx.file = &file;
    ctx.fileRemaining = deflatedDataSize;
    ctx.readBuf = fileReadBuffer;
    ctx.readBufSize = 1024;

    // One-shot mode: `data` holds the entire output, so back-references
    // resolve inside it and no 32KB window is allocated.
    InflateStream inflate;
    if (!inflate.init(false)) {
      LOG_ERR("ZIP", "Failed to init inflate stream");
      free(fileReadBuffer);
      free(data);
      return nullptr;
    }
    inflate.setFill(zipFillCallback, &ctx);

    if (!inflate.read(data, inflatedDataSize)) {
      LOG_ERR("ZIP", "Failed to inflate file");
      free(fileReadBuffer);
      free(data);
      return nullptr;
    }
    free(fileReadBuffer);

    // Continue out of block with data set
  } else {
    LOG_ERR("ZIP", "Unsupported compression method");
    free(data);
    return nullptr;
  }

  if (trailingNullByte) data[inflatedDataSize] = '\0';
  if (size) *size = inflatedDataSize;
  return data;
}

bool ZipFile::readFileToStream(const char* filename, Print& out, const size_t chunkSize, const bool allowEarlyStop) {
  if (chunkSize == 0) return false;
  const ScopedOpenClose zip{*this};
  if (!zip) return false;

  FileStatSlim fileStat = {};
  if (!loadFileStatSlim(filename, &fileStat)) return false;

  return readStatToStream(fileStat, out, chunkSize, allowEarlyStop);
}

bool ZipFile::readStatToStream(const FileStatSlim& fileStat, Print& out, const size_t chunkSize,
                               const bool allowEarlyStop, const bool requireExactCompressedBytes,
                               void (*yield)(void*), void* yieldContext) {
  const long fileOffset = getDataOffset(fileStat);
  if (fileOffset < 0) return false;

  if (!file.seek(fileOffset)) {
    LOG_ERR("ZIP", "Failed to seek to file data");
    return false;
  }
  const auto deflatedDataSize = fileStat.compressedSize;
  const auto inflatedDataSize = fileStat.uncompressedSize;

  if (fileStat.method == ZIP_METHOD_STORED) {
    const size_t archiveSize = file.size();
    if (static_cast<size_t>(fileOffset) > archiveSize ||
        inflatedDataSize > archiveSize - static_cast<size_t>(fileOffset)) {
      LOG_ERR("ZIP", "Stored file exceeds archive size");
      return false;
    }
    // no deflation, just read content
    const auto buffer = static_cast<uint8_t*>(malloc(chunkSize));
    if (!buffer) {
      LOG_ERR("ZIP", "Failed to allocate memory for buffer");
      return false;
    }

    size_t remaining = inflatedDataSize;
    while (remaining > 0) {
      if (yield) yield(yieldContext);
      const size_t requested = remaining < chunkSize ? remaining : chunkSize;
      const int result = file.read(buffer, requested);
      if (result <= 0 || static_cast<size_t>(result) > requested) {
        LOG_ERR("ZIP", "Could not read more bytes");
        free(buffer);
        return false;
      }
      const size_t dataRead = static_cast<size_t>(result);

      if (out.write(buffer, dataRead) != dataRead) {
        free(buffer);
        if (allowEarlyStop) return true;  // sink has what it needs
        LOG_ERR("ZIP", "Failed to write all output bytes to stream");
        return false;
      }
      remaining -= dataRead;
    }

    free(buffer);
    return true;
  }

  if (fileStat.method == ZIP_METHOD_DEFLATED) {
    auto* fileReadBuffer = static_cast<uint8_t*>(malloc(chunkSize));
    if (!fileReadBuffer) {
      LOG_ERR("ZIP", "Failed to allocate memory for zip file read buffer");
      return false;
    }

    auto* outputBuffer = static_cast<uint8_t*>(malloc(chunkSize));
    if (!outputBuffer) {
      LOG_ERR("ZIP", "Failed to allocate memory for output buffer");
      free(fileReadBuffer);
      return false;
    }

    ZipInflateCtx ctx;
    ctx.file = &file;
    ctx.fileRemaining = deflatedDataSize;
    ctx.readBuf = fileReadBuffer;
    ctx.readBufSize = chunkSize;

    InflateStream inflate;
    if (!inflate.init(true)) {
      LOG_ERR("ZIP", "Failed to init inflate stream");
      free(outputBuffer);
      free(fileReadBuffer);
      return false;
    }
    inflate.setFill(zipFillCallback, &ctx);

    bool success = false;
    size_t totalProduced = 0;

    while (true) {
      if (yield) yield(yieldContext);
      size_t produced;
      const InflateStream::Status status = inflate.readAtMost(outputBuffer, chunkSize, &produced);

      totalProduced += produced;
      if (totalProduced > static_cast<size_t>(inflatedDataSize)) {
        LOG_ERR("ZIP", "Decompressed size exceeds expected (%zu > %zu)", totalProduced,
                static_cast<size_t>(inflatedDataSize));
        break;
      }

      if (produced > 0) {
        if (out.write(outputBuffer, produced) != produced) {
          if (allowEarlyStop) {
            success = true;  // sink has what it needs
          } else {
            LOG_ERR("ZIP", "Failed to write all output bytes to stream");
          }
          break;
        }
      }

      if (status == InflateStream::Status::Done) {
        if (requireExactCompressedBytes && (ctx.fileRemaining || inflate.unconsumedInputBytes())) {
          LOG_ERR("ZIP", "Compressed member has trailing bytes");
          break;
        }
        if (totalProduced != static_cast<size_t>(inflatedDataSize)) {
          LOG_ERR("ZIP", "Decompressed size mismatch (expected %zu, got %zu)", static_cast<size_t>(inflatedDataSize),
                  totalProduced);
          break;
        }
        LOG_DBG("ZIP", "Decompressed %d bytes into %d bytes", deflatedDataSize, inflatedDataSize);
        success = true;
        break;
      }

      if (status == InflateStream::Status::Error) {
        LOG_ERR("ZIP", "Decompression failed");
        break;
      }
      // InflateStream::Status::Ok: output buffer full, continue
    }

    free(outputBuffer);
    free(fileReadBuffer);
    return success;  // inflate destructor frees the decompressor state + window
  }

  LOG_ERR("ZIP", "Unsupported compression method");
  return false;
}
