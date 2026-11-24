#pragma once

// Picco reader cache. It is not a persistent cache format.
#include <HalMemory.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

class PageRasterCache {
 public:
  static constexpr size_t kEntries = 5;
  static constexpr size_t kPsramReserve = 512 * 1024;

  struct Entry {
    HalMemory::PsramBuffer pixels;
    int page = -1;
    uint32_t used = 0;
    bool ready = false;
    // A completed image-free page with no links or footnotes can be shown
    // using only its pixels and saved-position offset.
    std::optional<uint32_t> visibleTextOffset;
  };

  void clear() {
    for (auto& entry : entries_) entry = {};
    clock_ = 0;
  }

  bool contains(int page) const {
    for (const auto& entry : entries_)
      if (entry.ready && entry.page == page) return true;
    return false;
  }

  Entry* find(int page) {
    for (auto& entry : entries_) {
      if (entry.ready && entry.page == page) {
        entry.used = ++clock_;
        return &entry;
      }
    }
    return nullptr;
  }

  Entry* prepare(int page, size_t bytes) {
    Entry* selected = nullptr;
    for (auto& entry : entries_) {
      if (!entry.ready) {
        selected = &entry;
        break;
      }
      if (!selected || entry.used < selected->used) selected = &entry;
    }
    if (!selected) return nullptr;
    if (!selected->pixels) {
      const auto heap = HalMemory::getPsramHeap();
      if (heap.freeBytes < bytes + kPsramReserve || heap.largestBlockBytes < bytes) return nullptr;
      selected->pixels = HalMemory::allocatePsram(bytes);
      if (!selected->pixels) return nullptr;
    }
    selected->page = page;
    selected->ready = false;
    selected->visibleTextOffset.reset();
    selected->used = ++clock_;
    return selected;
  }

 private:
  std::array<Entry, kEntries> entries_{};
  uint32_t clock_ = 0;
};
