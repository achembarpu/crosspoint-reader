#include "SpillIndex.h"

#include <HalMemory.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr uint8_t SPILL_MARKER[8] = {'X', 'P', 'Z', 'I', 'D', 'X', 1, 0};
struct RunReader {
  HalFile& file;
  SpillIndex::Record* buffer;
  size_t next;
  size_t end;
  size_t position = 0;
  size_t available = 0;

  bool peek(SpillIndex::Record& record) {
    if (position == available) {
      if (next == end) return false;
      const size_t amount = std::min(end - next, size_t{64});
      if (!file.seek(sizeof(SPILL_MARKER) + next * sizeof(record)) ||
          file.read(buffer, amount * sizeof(record)) != static_cast<int>(amount * sizeof(record)))
        return false;
      next += amount;
      position = 0;
      available = amount;
    }
    record = buffer[position];
    return true;
  }

  bool empty() const { return next == end && position == available; }
  void consume() { ++position; }
};
}  // namespace

static_assert(sizeof(SpillIndex::Record) == 8);

SpillIndex::SpillIndex(const char* firstPath, const char* secondPath, Compare compare, void* context)
    : paths{firstPath, secondPath}, compare(compare), context(context) {}

SpillIndex::~SpillIndex() {
  if (file.isOpen() && !file.close()) LOG_ERR("ZIP", "Failed to close spill index");
  for (unsigned i = 0; i < 2; ++i) {
    if (owned[i] && !Storage.remove(paths[i])) LOG_ERR("ZIP", "Failed to remove spill index");
  }
}

bool SpillIndex::removeStale(const char* path) {
  if (!Storage.exists(path)) return true;
  HalFile candidate;
  if (!Storage.openFileForRead("ZIP", path, candidate)) return false;
  uint8_t marker[sizeof(SPILL_MARKER)]{};
  const int read = candidate.read(marker, sizeof(marker));
  const bool closed = candidate.close();
  if (!closed || read < 0) return false;
  if (read != static_cast<int>(sizeof(marker)) || memcmp(marker, SPILL_MARKER, sizeof(marker)) != 0) return true;
  return Storage.remove(path);
}

bool SpillIndex::fail() {
  LOG_ERR("ZIP", "Spill index failed");
  failed = true;
  return false;
}

bool SpillIndex::initialize() {
  if (initialized) return true;
  if (!paths[0] || !paths[1] || !paths[0][0] || !paths[1][0] || !compare) return fail();
  constexpr size_t headroom = 16 * 1024;
  constexpr size_t bytes = RUN_SLAB_RECORDS * sizeof(Record);
  for (size_t i = 0; i < RUN_SLABS; ++i) {
    const auto heap = HalMemory::getInternalHeap();
    if (heap.freeBytes < headroom + bytes || heap.largestBlockBytes < headroom + bytes) break;
    runSlabs[i] = makeUniqueNoThrow<Record[]>(RUN_SLAB_RECORDS);
    if (!runSlabs[i]) break;
    runRecords += RUN_SLAB_RECORDS;
  }
  if (!runRecords) {
    const auto heap = HalMemory::getInternalHeap();
    if (heap.freeBytes >= 12 * 1024 + bytes && heap.largestBlockBytes >= 12 * 1024 + bytes)
      runSlabs[0] = makeUniqueNoThrow<Record[]>(RUN_SLAB_RECORDS);
    if (runSlabs[0]) runRecords = RUN_SLAB_RECORDS;
  }
  if (!runRecords) {
    LOG_ERR("ZIP", "Failed to allocate spill index buffer");
    return fail();
  }
  file = Storage.open(paths[0], O_RDWR | O_CREAT | O_EXCL);
  if (!file) return fail();
  owned[0] = true;
  if (file.write(SPILL_MARKER, sizeof(SPILL_MARKER)) != sizeof(SPILL_MARKER)) return fail();
  HalFile spare = Storage.open(paths[1], O_RDWR | O_CREAT | O_EXCL);
  if (!spare) return fail();
  owned[1] = true;
  if (spare.write(SPILL_MARKER, sizeof(SPILL_MARKER)) != sizeof(SPILL_MARKER)) return fail();
  if (!spare.close()) return fail();
  initialized = true;
  return true;
}

bool SpillIndex::compareRecords(const Record& a, const Record& b, int& order) {
  if (a.hash != b.hash) {
    order = a.hash < b.hash ? -1 : 1;
    return true;
  }
  return compare(context, a, b, order);
}

bool SpillIndex::siftDown(size_t root, size_t end) {
  while (root < end / 2) {
    size_t child = root * 2 + 1;
    int order;
    if (child + 1 < end) {
      if (!compareRecords(runAt(child), runAt(child + 1), order)) return false;
      if (order < 0) ++child;
    }
    if (!compareRecords(runAt(root), runAt(child), order)) return false;
    if (order >= 0) return true;
    std::swap(runAt(root), runAt(child));
    root = child;
  }
  return true;
}

bool SpillIndex::writeRun() {
  for (size_t i = buffered / 2; i > 0; --i) {
    if (!siftDown(i - 1, buffered)) return fail();
  }
  for (size_t end = buffered; end > 1; --end) {
    std::swap(runAt(0), runAt(end - 1));
    if (!siftDown(0, end - 1)) return fail();
  }
  for (size_t start = 0; start < buffered; start += RUN_SLAB_RECORDS) {
    const size_t count = std::min(buffered - start, RUN_SLAB_RECORDS);
    const size_t bytes = count * sizeof(Record);
    if (file.write(runSlabs[start / RUN_SLAB_RECORDS].get(), bytes) != bytes) return fail();
  }
  buffered = 0;
  return true;
}

bool SpillIndex::append(Record record) {
  if (failed || finished || count == MAX_RECORDS || (record.hash & UNIQUE_HASH)) return false;
  if (!initialize()) return false;
  runAt(buffered++) = record;
  ++count;
  return buffered != runRecords || writeRun();
}

bool SpillIndex::mergePass(size_t runSize) {
  HalFile left = Storage.open(paths[active], O_RDONLY);
  HalFile right = Storage.open(paths[active], O_RDONLY);
  HalFile output = Storage.open(paths[1 - active], O_RDWR);
  if (!left || !right || !output) return fail();
  if (!output.seek(HEADER_BYTES)) return fail();
  size_t outputCount = 0;
  Record* out = runSlabs[0].get() + 2 * IO_RECORDS;
  const bool finalPass = runSize >= (count + 1) / 2;
  bool havePending = false, pendingHasPrevious = false;
  Record pending{};
  const auto writeRecord = [&](Record record) {
    out[outputCount++] = record;
    if (outputCount != IO_RECORDS) return true;
    const size_t bytes = outputCount * sizeof(Record);
    if (output.write(out, bytes) != bytes) return false;
    outputCount = 0;
    return true;
  };
  const auto emit = [&](Record record) {
    if (!finalPass) return writeRecord(record);
    const bool same = havePending && pending.hash == record.hash;
    if (havePending) {
      if (!pendingHasPrevious && !same) pending.hash |= UNIQUE_HASH;
      if (!writeRecord(pending)) return false;
    }
    pending = record;
    pendingHasPrevious = same;
    havePending = true;
    return true;
  };
  for (size_t start = 0; start < count; start += 2 * runSize) {
    const size_t middle = std::min(start + runSize, count);
    const size_t end = std::min(middle + runSize, count);
    RunReader a{left, runSlabs[0].get(), start, middle};
    RunReader b{right, runSlabs[0].get() + IO_RECORDS, middle, end};
    while (!a.empty() || !b.empty()) {
      Record ar{}, br{};
      if ((!a.empty() && !a.peek(ar)) || (!b.empty() && !b.peek(br))) return fail();
      int order = 0;
      if (!a.empty() && !b.empty() && !compareRecords(ar, br, order)) return fail();
      if (b.empty() || (!a.empty() && order <= 0)) {
        if (!emit(ar)) return fail();
        a.consume();
      } else {
        if (!emit(br)) return fail();
        b.consume();
      }
    }
  }
  if (havePending) {
    if (!pendingHasPrevious) pending.hash |= UNIQUE_HASH;
    if (!writeRecord(pending)) return fail();
  }
  const size_t bytes = outputCount * sizeof(Record);
  if (bytes && output.write(out, bytes) != bytes) return fail();
  const bool leftClosed = left.close();
  const bool rightClosed = right.close();
  const bool outputClosed = output.close();
  if (!leftClosed || !rightClosed || !outputClosed) return fail();
  active = 1 - active;
  return true;
}

bool SpillIndex::finish() {
  if (failed) return false;
  if (finished) return true;
  if (!count) {
    compare = nullptr;
    context = nullptr;
    finished = true;
    return true;
  }
  if (buffered && !writeRun()) return false;
  if (!file.close()) return fail();
  for (size_t runSize = runRecords; runSize < count; runSize *= 2) {
    if (!mergePass(runSize)) return false;
  }
  for (auto& slab : runSlabs) slab.reset();
  file = Storage.open(paths[active], O_RDONLY);
  if (!file) return fail();
  constexpr size_t headroom = 16 * 1024;
  const size_t wanted = std::min<size_t>(count, (1u << CACHE_LEVELS) - 1);
  for (size_t i = 0; i < CACHE_SLABS && cacheCapacity < wanted; ++i) {
    const auto heap = HalMemory::getInternalHeap();
    constexpr size_t bytes = CACHE_SLAB_RECORDS * sizeof(CachedRecord);
    if (heap.freeBytes < headroom + bytes || heap.largestBlockBytes < headroom + bytes) break;
    lookupCache[i] = makeUniqueNoThrow<CachedRecord[]>(CACHE_SLAB_RECORDS);
    if (!lookupCache[i]) break;
    for (size_t j = 0; j < CACHE_SLAB_RECORDS; ++j) lookupCache[i][j].index = UINT32_MAX;
    cacheCapacity += CACHE_SLAB_RECORDS;
  }
  if (!fillLookupCache()) return fail();
  compare = nullptr;
  context = nullptr;
  finished = true;
  return true;
}

bool SpillIndex::fillLookupCache() {
  if (!cacheCapacity) return true;

  // A heap-array node's bits after its leading one encode the binary-search path.
  const auto recordIndex = [this](const size_t node, size_t& index) {
    const size_t path = node + 1;
    size_t bit = 1;
    while ((bit << 1) <= path) bit <<= 1;
    size_t begin = 0, end = count;
    for (bit >>= 1; bit && begin < end; bit >>= 1) {
      const size_t mid = begin + (end - begin) / 2;
      if (path & bit)
        begin = mid + 1;
      else
        end = mid;
    }
    if (begin >= end) return false;
    index = begin + (end - begin) / 2;
    return true;
  };

  // While filling the lower levels, use the first allocated slab as a read
  // buffer. It is restored below before the index becomes visible to callers.
  constexpr size_t bufferRecords = CACHE_SLAB_RECORDS * sizeof(CachedRecord) / sizeof(Record);
  auto* const buffer = reinterpret_cast<uint8_t*>(lookupCache[0].get());
  size_t windowStart = 0, windowSize = 0;
  size_t node = 0;
  while (node * 2 + 1 < cacheCapacity) node = node * 2 + 1;
  for (;;) {
    size_t index = 0;
    if (node >= CACHE_SLAB_RECORDS && recordIndex(node, index)) {
      if (index < windowStart || index - windowStart >= windowSize) {
        windowStart = index;
        windowSize = std::min(bufferRecords, count - index);
        const size_t bytes = windowSize * sizeof(Record);
        if (!file.seek(HEADER_BYTES + windowStart * sizeof(Record)) ||
            file.read(buffer, bytes) != static_cast<int>(bytes))
          return false;
      }
      Record record{};
      memcpy(&record, buffer + (index - windowStart) * sizeof(record), sizeof(record));
      cacheAt(node) = {static_cast<uint32_t>(index), record};
    }
    const size_t right = node * 2 + 2;
    if (right < cacheCapacity) {
      node = right;
      while (node * 2 + 1 < cacheCapacity) node = node * 2 + 1;
    } else {
      while (node && !(node & 1)) node = (node - 1) / 2;
      if (!node) break;
      node = (node - 1) / 2;
    }
  }

  for (size_t i = 0; i < CACHE_SLAB_RECORDS; ++i) cacheAt(i).index = UINT32_MAX;
  for (size_t i = 0; i < CACHE_SLAB_RECORDS; ++i) {
    size_t index = 0;
    if (!recordIndex(i, index)) continue;
    Record record{};
    if (!file.seek(HEADER_BYTES + index * sizeof(record)) ||
        file.read(&record, sizeof(record)) != static_cast<int>(sizeof(record)))
      return false;
    cacheAt(i) = {static_cast<uint32_t>(index), record};
  }
  return true;
}

bool SpillIndex::read(size_t index, Record& record, size_t probeNode, bool* uniqueHash) const {
  if (!finished || index >= count) return false;
  if (probeNode != SIZE_MAX) {
    if (probeNode < cacheCapacity && cacheAt(probeNode).index == index) {
      record = cacheAt(probeNode).record;
      if (uniqueHash) *uniqueHash = (record.hash & UNIQUE_HASH) != 0;
      record.hash &= ~UNIQUE_HASH;
      return true;
    }
  } else {
    size_t lo = 0, hi = count, node = 0;
    while (lo < hi && node < cacheCapacity) {
      const size_t mid = lo + (hi - lo) / 2;
      if (mid == index && cacheAt(node).index == index) {
        record = cacheAt(node).record;
        if (uniqueHash) *uniqueHash = (record.hash & UNIQUE_HASH) != 0;
        record.hash &= ~UNIQUE_HASH;
        return true;
      }
      if (index < mid) {
        hi = mid;
        node = node * 2 + 1;
      } else {
        lo = mid + 1;
        node = node * 2 + 2;
      }
    }
  }
  if (!file.seek(HEADER_BYTES + index * sizeof(Record)) ||
      file.read(&record, sizeof(record)) != static_cast<int>(sizeof(record)))
    return false;
  if (uniqueHash) *uniqueHash = (record.hash & UNIQUE_HASH) != 0;
  record.hash &= ~UNIQUE_HASH;
  return true;
}
