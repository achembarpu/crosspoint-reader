#pragma once

#include <AsciiText.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>

// Own exact ancestor identities only while publisher CSS needs contextual
// matching. Slices use offsets so growing the arena never leaves stale views.
// A failed push does not change the stack; the caller must abort that layout.
// Returned views are borrowed only until the next successful push or pop.
class CssExactAncestors {
 public:
  static constexpr size_t MAX_DEPTH = 16;
  static constexpr size_t MAX_CLASSES = 4;
  static constexpr size_t MAX_TOKEN = 256;
  static constexpr size_t MAX_BYTES = MAX_DEPTH * (MAX_CLASSES + 2) * MAX_TOKEN;
  static_assert(MAX_BYTES <= UINT16_MAX);
  enum class Result : uint8_t { Ready, Limit, OutOfMemory };

  Result push(std::string_view tag, std::string_view id, std::string_view classAttr) {
    if (depth_ == MAX_DEPTH) return Result::Limit;
    std::array<std::string_view, MAX_CLASSES> classes{};
    size_t count = 0;
    for (size_t pos = 0; pos < classAttr.size();) {
      while (pos < classAttr.size() && isAsciiWhitespace(classAttr[pos])) ++pos;
      const size_t start = pos;
      while (pos < classAttr.size() && !isAsciiWhitespace(classAttr[pos])) ++pos;
      if (pos == start) continue;
      if (count == MAX_CLASSES) return Result::Limit;
      classes[count++] = classAttr.substr(start, pos - start);
    }
    const auto accepted = [](std::string_view value) { return value.size() <= MAX_TOKEN ? value.size() : size_t(0); };
    size_t needed = accepted(tag) + accepted(id);
    for (size_t i = 0; i < count; ++i) needed += accepted(classes[i]);
    const auto result = reserve(used_ + needed);
    if (result != Result::Ready) return result;
    Entry next{};
    next.mark = static_cast<uint16_t>(used_);
    next.tag = store(tag);
    next.id = store(id);
    next.classCount = static_cast<uint8_t>(count);
    for (size_t i = 0; i < count; ++i) next.classes[i] = store(classes[i]);
    entries_[depth_++] = next;
    return Result::Ready;
  }
  bool pop() {
    if (!depth_) return false;
    used_ = entries_[--depth_].mark;
    return true;
  }
  size_t depth() const { return depth_; }
  std::string_view tag(size_t index) const { return index < depth_ ? view(entries_[index].tag) : std::string_view{}; }
  std::string_view id(size_t index) const { return index < depth_ ? view(entries_[index].id) : std::string_view{}; }
  size_t classCount(size_t index) const { return index < depth_ ? entries_[index].classCount : 0; }
  std::string_view classAt(size_t index, size_t classIndex) const {
    return index < depth_ && classIndex < entries_[index].classCount ? view(entries_[index].classes[classIndex])
                                                                     : std::string_view{};
  }
  size_t capacityBytes() const { return capacity_; }
  size_t usedBytes() const { return used_; }

 private:
  struct Slice { uint16_t offset = 0, length = 0; };
  struct Entry {
    Slice tag, id;
    std::array<Slice, MAX_CLASSES> classes{};
    uint16_t mark = 0;
    uint8_t classCount = 0;
  };
  Result reserve(size_t needed) {
    if (needed > MAX_BYTES) return Result::Limit;
    if (needed <= capacity_) return Result::Ready;
    size_t capacity = capacity_ ? capacity_ : 256;
    while (capacity < needed) capacity = std::min(capacity * 2, MAX_BYTES);
    auto grown = std::unique_ptr<char[]>(new (std::nothrow) char[capacity]);
    if (!grown) return Result::OutOfMemory;
    if (used_) std::memcpy(grown.get(), bytes_.get(), used_);
    bytes_ = std::move(grown);
    capacity_ = capacity;
    return Result::Ready;
  }
  Slice store(std::string_view value) {
    if (value.empty() || value.size() > MAX_TOKEN) return {};
    const Slice slice{static_cast<uint16_t>(used_), static_cast<uint16_t>(value.size())};
    std::memcpy(bytes_.get() + used_, value.data(), value.size());
    used_ += value.size();
    return slice;
  }
  std::string_view view(Slice slice) const {
    return slice.length ? std::string_view(bytes_.get() + slice.offset, slice.length) : std::string_view{};
  }
  std::array<Entry, MAX_DEPTH> entries_{};
  std::unique_ptr<char[]> bytes_;
  size_t depth_ = 0, used_ = 0, capacity_ = 0;
};
