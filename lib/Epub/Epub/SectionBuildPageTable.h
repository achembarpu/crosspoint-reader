#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <utility>

#if FREEINK_DEVICE_PICCO
#include <HalMemory.h>
#endif

#include "PageItems.h"

namespace sectionCache {

struct BuildPageEntry {
  uint32_t fileOffset;
  uint16_t paragraphIndex;
  uint16_t listItemIndex;
  uint32_t visibleTextOffset;
};

// Bounded checked allocations allow a failed build to retain its published slot.
class BuildPageTable {
  static constexpr size_t entriesPerSlab = 32;
  static constexpr uint16_t maxPages = std::numeric_limits<uint16_t>::max();
  static constexpr uint16_t maxSlabs = (size_t{maxPages} + entriesPerSlab - 1) / entriesPerSlab;
  using Slab = std::array<BuildPageEntry, entriesPerSlab>;
#if FREEINK_DEVICE_PICCO
  using SlabOwner = HalMemory::PsramBuffer;
  static SlabOwner allocateSlab() {
    auto storage = HalMemory::allocatePsram(sizeof(Slab));
    if (storage) new (storage.get()) Slab;
    return storage;
  }
#else
  using SlabOwner = std::unique_ptr<Slab>;
  static SlabOwner allocateSlab() { return makeUniqueNoThrow<Slab>(); }
#endif
  PageItems<SlabOwner, maxSlabs> slabs;
  uint16_t count = 0;

  BuildPageEntry& entryAt(size_t index) const {
    return (*reinterpret_cast<Slab*>(slabs[index / entriesPerSlab].get()))[index % entriesPerSlab];
  }

 public:
  bool tryAppend(const BuildPageEntry& entry) {
    if (count == maxPages) return false;
    if (count % entriesPerSlab == 0) {
      auto slab = allocateSlab();
      if (!slab || !slabs.tryPushBack(std::move(slab))) return false;
    }
    entryAt(count) = entry;
    ++count;
    return true;
  }

  size_t size() const { return count; }
  bool empty() const { return count == 0; }
  const BuildPageEntry& operator[](size_t index) const { return entryAt(index); }
  const BuildPageEntry& back() const { return (*this)[count - 1]; }
};

}  // namespace sectionCache
