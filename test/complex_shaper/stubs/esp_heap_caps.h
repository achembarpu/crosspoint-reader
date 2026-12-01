#pragma once
#include <cstddef>
#include <cstdlib>

constexpr unsigned MALLOC_CAP_SPIRAM = 1;
constexpr unsigned MALLOC_CAP_INTERNAL = 2;
constexpr unsigned MALLOC_CAP_8BIT = 4;
namespace fakeHeap {
inline size_t internalFree = 128 * 1024;
inline size_t internalLargest = 64 * 1024;
inline bool psramAvailable = true;
inline unsigned wrongCapabilities = 0;
inline unsigned allocations = 0;
inline int failAt = -1;
}  // namespace fakeHeap
inline size_t heap_caps_get_free_size(unsigned caps) {
  return (caps & MALLOC_CAP_INTERNAL) ? fakeHeap::internalFree : 0;
}
inline size_t heap_caps_get_largest_free_block(unsigned caps) {
  return (caps & MALLOC_CAP_INTERNAL) ? fakeHeap::internalLargest : 0;
}
inline void* heap_caps_malloc(size_t size, unsigned caps) {
  ++fakeHeap::allocations;
  if ((caps & MALLOC_CAP_SPIRAM) == 0) ++fakeHeap::wrongCapabilities;
  return fakeHeap::psramAvailable && static_cast<int>(fakeHeap::allocations) != fakeHeap::failAt ? std::malloc(size)
                                                                                                 : nullptr;
}
inline void* heap_caps_realloc(void* ptr, size_t size, unsigned caps) {
  ++fakeHeap::allocations;
  if ((caps & MALLOC_CAP_SPIRAM) == 0) ++fakeHeap::wrongCapabilities;
  return fakeHeap::psramAvailable && static_cast<int>(fakeHeap::allocations) != fakeHeap::failAt
             ? std::realloc(ptr, size)
             : nullptr;
}
