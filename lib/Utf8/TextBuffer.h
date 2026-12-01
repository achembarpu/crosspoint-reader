#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>

// Move-only, NUL-terminated text whose storage growth can fail. The caller
// owns the allocation policy; a failed append leaves existing bytes intact.
class TextBuffer {
 public:
  using Reallocate = void* (*)(void*, size_t);
  using Free = void (*)(void*);

  explicit TextBuffer(Reallocate allocate = std::realloc, Free release = std::free,
                      size_t limit = std::numeric_limits<size_t>::max() - 1)
      : allocate_(allocate), release_(release), limit_(limit) {}
  ~TextBuffer() { release_(data_); }
  TextBuffer(const TextBuffer&) = delete;
  TextBuffer& operator=(const TextBuffer&) = delete;
  TextBuffer(TextBuffer&& other) noexcept : TextBuffer() { swap(other); }
  TextBuffer& operator=(TextBuffer&& other) noexcept {
    TextBuffer moved(std::move(other));
    swap(moved);
    return *this;
  }

  // A buffer may change allocator only before it owns storage.
  bool setAllocator(Reallocate allocate, Free release, size_t limit) {
    if (data_ && (allocate_ != allocate || release_ != release || limit_ != limit)) return false;
    allocate_ = allocate;
    release_ = release;
    limit_ = limit;
    return true;
  }
  bool reserve(size_t wanted) {
    if (!ok_ || wanted > limit_ || wanted == std::numeric_limits<size_t>::max()) return ok_ = false;
    if (wanted <= capacity_) return true;
    void* memory = allocate_(data_, wanted + 1);
    if (!memory) return ok_ = false;
    data_ = static_cast<char*>(memory);
    capacity_ = wanted;
    data_[size_] = '\0';
    return true;
  }
  bool append(const char* bytes, size_t count) {
    if (!ok_ || count > limit_ - size_) return ok_ = false;
    const size_t wanted = size_ + count;
    if (wanted > capacity_) {
      size_t grown = capacity_ ? capacity_ : 32;
      if (grown > limit_) grown = limit_;
      while (grown < wanted) {
        if (grown > limit_ / 2) {
          grown = limit_;
          break;
        }
        grown *= 2;
      }
      if (!reserve(grown)) return false;
    }
    if (count) std::memcpy(data_ + size_, bytes, count);
    size_ = wanted;
    if (data_) data_[size_] = '\0';
    return true;
  }
  void clear() {
    size_ = 0;
    ok_ = true;
    if (data_) data_[0] = '\0';
  }
  void release() {
    release_(data_);
    data_ = nullptr;
    size_ = capacity_ = 0;
    ok_ = true;
  }
  void resize(size_t size) {
    if (size <= size_) {
      size_ = size;
      if (data_) data_[size_] = '\0';
    }
  }
  const char* data() const { return data_ ? data_ : ""; }
  const char* c_str() const { return data(); }
  size_t size() const { return size_; }
  bool empty() const { return size_ == 0; }
  bool ok() const { return ok_; }
  void fail() { ok_ = false; }

 private:
  void swap(TextBuffer& other) noexcept {
    std::swap(allocate_, other.allocate_);
    std::swap(release_, other.release_);
    std::swap(limit_, other.limit_);
    std::swap(data_, other.data_);
    std::swap(size_, other.size_);
    std::swap(capacity_, other.capacity_);
    std::swap(ok_, other.ok_);
  }
  Reallocate allocate_;
  Free release_;
  size_t limit_;
  char* data_ = nullptr;
  size_t size_ = 0;
  size_t capacity_ = 0;
  bool ok_ = true;
};
