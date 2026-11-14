#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Groups a stopped heap trace by its full allocation stack. The caller owns
// storage, filters the memory pool, and reports trace/group overflow separately.
template <size_t Capacity>
class HeapOwnerGroups {
 public:
  static constexpr size_t STACK_DEPTH = 4;
  struct Group {
    uintptr_t stack[STACK_DEPTH] = {};
    uint32_t bytes = 0;
    uint32_t allocations = 0;
  };

  void clear() {
    count_ = 0;
    omittedBytes_ = omittedAllocations_ = 0;
  }

  void add(const uintptr_t (&stack)[STACK_DEPTH], uint32_t bytes) {
    for (size_t i = 0; i < count_; ++i) {
      if (std::memcmp(groups_[i].stack, stack, sizeof(stack)) == 0) {
        groups_[i].bytes += bytes;
        ++groups_[i].allocations;
        return;
      }
    }
    if (count_ == Capacity) {
      omittedBytes_ += bytes;
      ++omittedAllocations_;
      return;
    }
    auto& group = groups_[count_++];
    std::memcpy(group.stack, stack, sizeof(stack));
    group.bytes = bytes;
    group.allocations = 1;
  }

  void sortByBytes() {
    for (size_t i = 1; i < count_; ++i) {
      Group current = groups_[i];
      size_t j = i;
      while (j && groups_[j - 1].bytes < current.bytes) {
        groups_[j] = groups_[j - 1];
        --j;
      }
      groups_[j] = current;
    }
  }

  size_t size() const { return count_; }
  const Group& operator[](size_t i) const { return groups_[i]; }
  uint32_t omittedBytes() const { return omittedBytes_; }
  uint32_t omittedAllocations() const { return omittedAllocations_; }

 private:
  Group groups_[Capacity] = {};
  size_t count_ = 0;
  uint32_t omittedBytes_ = 0;
  uint32_t omittedAllocations_ = 0;
};
