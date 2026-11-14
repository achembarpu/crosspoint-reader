#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>

struct RasterTestMemory {
  static inline size_t free = 8 * 1024 * 1024;
  static inline size_t largest = 8 * 1024 * 1024;
  static inline int allocations = 0;
  static inline int releases = 0;
  static inline bool fail = false;
};
class HalMemory {
 public:
  struct HeapStats {
    size_t freeBytes, totalBytes, minFreeBytes, largestBlockBytes;
  };
  struct PsramDeleter {
    void operator()(uint8_t* ptr) const {
      if (ptr) {
        ++RasterTestMemory::releases;
        delete[] ptr;
      }
    }
  };
  using PsramBuffer = std::unique_ptr<uint8_t[], PsramDeleter>;
  static HeapStats getPsramHeap() {
    return {RasterTestMemory::free, RasterTestMemory::free, RasterTestMemory::free, RasterTestMemory::largest};
  }
  static PsramBuffer allocatePsram(size_t bytes) {
    if (RasterTestMemory::fail) return {};
    ++RasterTestMemory::allocations;
    return PsramBuffer(new uint8_t[bytes]);
  }
};
