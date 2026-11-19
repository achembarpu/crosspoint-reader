#pragma once

#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

// Owns the variable-length records in a page. All growth is checked because
// std::vector cannot report allocation failure with exceptions disabled.
template <typename T, uint16_t Limit>
class PageItems {
  static_assert(std::is_nothrow_default_constructible_v<T>);
  static_assert(std::is_nothrow_move_assignable_v<T>);

  std::unique_ptr<T[]> items;
  uint16_t count = 0;
  uint16_t allocated = 0;

 public:
  PageItems() = default;
  PageItems(PageItems&& other) noexcept { *this = std::move(other); }
  PageItems& operator=(PageItems&& other) noexcept {
    items = std::move(other.items);
    count = std::exchange(other.count, 0);
    allocated = std::exchange(other.allocated, 0);
    return *this;
  }

  size_t size() const { return count; }
  size_t capacity() const { return allocated; }
  bool empty() const { return count == 0; }
  T* data() { return items.get(); }
  const T* data() const { return items.get(); }
  T* begin() { return data(); }
  T* end() { return data() + count; }
  const T* begin() const { return data(); }
  const T* end() const { return data() + count; }
  T& operator[](size_t index) { return items[index]; }
  const T& operator[](size_t index) const { return items[index]; }
  T& front() { return items[0]; }
  const T& front() const { return items[0]; }
  T& back() { return items[count - 1]; }
  const T& back() const { return items[count - 1]; }

  [[nodiscard]] bool tryReserve(size_t requested) {
    if (requested <= allocated) return true;
    if (requested > Limit) {
      LOG_ERR("PGE", "Too many page records: %zu (limit %u)", requested, static_cast<unsigned>(Limit));
      return false;
    }
    auto next = makeUniqueNoThrow<T[]>(requested);
    if (!next) {
      LOG_ERR("PGE", "OOM: page records (%zu bytes)", requested * sizeof(T));
      return false;
    }
    if (count != 0) std::move(begin(), end(), next.get());
    items = std::move(next);
    allocated = static_cast<uint16_t>(requested);
    return true;
  }

  [[nodiscard]] T* tryAppend() {
    if (count == Limit) return nullptr;
    if (count == allocated && !tryReserve(std::min<size_t>(Limit, count ? 2u * count : 1u))) return nullptr;
    return &items[count++];
  }

  [[nodiscard]] bool tryPushBack(T&& item) {
    auto* slot = tryAppend();
    if (!slot) return false;
    *slot = std::move(item);
    return true;
  }

  [[nodiscard]] bool tryResize(size_t requested) {
    if (!tryReserve(requested)) return false;
    while (count > requested) popBack();
    count = static_cast<uint16_t>(requested);
    return true;
  }

  void popBack() { items[--count] = T{}; }

  T* erase(T* position) {
    std::move(position + 1, end(), position);
    static_assert(std::is_trivially_copyable_v<T>);
    --count;
    return position;
  }
};
