#pragma once

#include <Memory.h>

#include <cstddef>
#include <limits>
#include <memory>

// The manifest gives the final size before the list is used. Allocate once and
// never grow; a failed allocation is reported to the caller.
template <typename T>
class FontManifestList {
 public:
  bool allocate(size_t count) {
    reset();
    if (count > static_cast<size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(T)) return false;
    if (count == 0) return true;
    items_ = makeUniqueNoThrow<T[]>(count);
    if (!items_) return false;
    capacity_ = count;
    return true;
  }
  void reset() {
    items_.reset();
    size_ = 0;
    capacity_ = 0;
  }
  void clear() { size_ = 0; }
  bool push_back(const T& item) {
    if (size_ == capacity_) return false;
    items_[size_++] = item;
    return true;
  }
  bool resize(size_t size) {
    if (size > capacity_) return false;
    size_ = size;
    return true;
  }
  size_t size() const { return size_; }
  bool empty() const { return size_ == 0; }
  T* data() { return items_.get(); }
  const T* data() const { return items_.get(); }
  T* begin() { return data(); }
  T* end() { return size_ ? data() + size_ : data(); }
  const T* begin() const { return data(); }
  const T* end() const { return size_ ? data() + size_ : data(); }
  T& operator[](size_t index) { return items_[index]; }
  const T& operator[](size_t index) const { return items_[index]; }

 private:
  std::unique_ptr<T[]> items_;
  size_t size_ = 0;
  size_t capacity_ = 0;
};
