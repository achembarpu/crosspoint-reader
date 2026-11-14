#pragma once
#include <cstddef>
namespace freeink {
class MemoryManager {
 public:
  static MemoryManager& instance() {
    static MemoryManager manager;
    return manager;
  }
  void ensureFree(size_t) {}
};
}  // namespace freeink
