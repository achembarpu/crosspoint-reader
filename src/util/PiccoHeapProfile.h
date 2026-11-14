#pragma once

#include <cstddef>
#include <cstdint>

namespace PiccoHeapProfile {
enum class Result { Ok, Unsupported, Busy, NotRunning, NoMemory, TraceError };
struct Summary {
  bool active = false;
  uint32_t records = 0, capacity = 0, allocations = 0, frees = 0, overflow = 0;
  uint32_t groups = 0, omittedBytes = 0, omittedAllocations = 0, internalBytes = 0;
};
struct Group {
  uint32_t bytes = 0, allocations = 0;
  uintptr_t stack[4] = {};
};
Result start();
Result stop();
void cancel();
Summary summary();
bool group(size_t index, Group& result);
}  // namespace PiccoHeapProfile
