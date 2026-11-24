#include "PageRasterCache.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

int main() {
  PageRasterCache cache;
  constexpr size_t bytes = 3 * 48000;
  for (int i = 0; i < 5; ++i) {
    auto* entry = cache.prepare(i, bytes);
    assert(entry && !entry->ready && !cache.find(i));
    entry->visibleTextOffset = i;
    entry->ready = true;
  }
  assert(RasterTestMemory::allocations == 5);
  assert(cache.find(0));
  auto* replacement = cache.prepare(5, bytes);
  assert(replacement && !replacement->visibleTextOffset && !cache.find(1));
  replacement->ready = true;
  assert(cache.find(0) && cache.find(5));
  assert(RasterTestMemory::allocations == 5);
  cache.clear();
  assert(RasterTestMemory::releases == 5 && !cache.find(0) && !cache.find(5));

  RasterTestMemory::free = PageRasterCache::kPsramReserve + bytes - 1;
  assert(!cache.prepare(6, bytes));
  RasterTestMemory::free += 1;
  RasterTestMemory::largest = bytes - 1;
  assert(!cache.prepare(6, bytes));
  RasterTestMemory::largest = bytes;
  RasterTestMemory::fail = true;
  assert(!cache.prepare(6, bytes));
  RasterTestMemory::fail = false;
  auto* entry = cache.prepare(6, bytes);
  assert(entry);
  entry->ready = true;
  assert(cache.find(6));
  cache.clear();
  assert(RasterTestMemory::releases == RasterTestMemory::allocations);
}
