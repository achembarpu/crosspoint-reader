#pragma once
#include <cstddef>

namespace HalMemory {
struct Heap {
  size_t freeBytes;
  size_t largestBlockBytes;
};
inline Heap getInternalHeap() { return {1024 * 1024, 1024 * 1024}; }
inline Heap getDefaultHeap() { return getInternalHeap(); }
}  // namespace HalMemory
