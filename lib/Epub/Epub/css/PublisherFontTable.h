#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>
#include <utility>

// Family indices are meaningful only with the CSS generation that created
// this table. One bounded arena keeps source names and paths fallible.
class PublisherFontTable {
 public:
  static constexpr size_t MAX_FAMILIES = 64;
  static constexpr size_t MAX_FACES = 32;
  static constexpr size_t MAX_NAME = 255;
  static constexpr size_t MAX_PATH = 255;
  static constexpr size_t MAX_BYTES = 12 * 1024;
  enum class Result : uint8_t { Ok, Invalid, Limit, OutOfMemory };
  struct Face {
    uint16_t offset = 0;
    uint8_t length = 0;
    uint8_t family = 0;
    uint8_t style = 0;
  };

  uint8_t familyCount() const { return familyCount_; }
  uint8_t faceCount() const { return faceCount_; }
  size_t usedBytes() const { return used_; }
  size_t capacityBytes() const { return capacity_; }
  std::string_view family(uint8_t id) const {
    if (!id || id > familyCount_) return {};
    const auto& item = families_[id - 1];
    return {bytes_.get() + item.offset, item.length};
  }
  const Face* face(size_t index) const { return index < faceCount_ ? &faces_[index] : nullptr; }
  std::string_view path(const Face& face) const {
    if (!bytes_ || face.offset > used_ || face.length > used_ - face.offset) return {};
    return {bytes_.get() + face.offset, face.length};
  }
  uint8_t findFamily(std::string_view name) const {
    for (uint8_t i = 0; i < familyCount_; ++i) {
      const auto existing = family(i + 1);
      if (existing.size() != name.size()) continue;
      bool same = true;
      for (size_t j = 0; j < name.size(); ++j) {
        if (lower(existing[j]) != lower(name[j])) {
          same = false;
          break;
        }
      }
      if (same) return i + 1;
    }
    return 0;
  }
  Result internFamily(std::string_view name, uint8_t& id) {
    id = 0;
    if (name.empty() || name.size() > MAX_NAME || name.find('\0') != std::string_view::npos) return Result::Invalid;
    if ((id = findFamily(name)) != 0) return Result::Ok;
    if (familyCount_ == MAX_FAMILIES) return Result::Limit;
    const auto result = reserve(name.size());
    if (result != Result::Ok) return result;
    families_[familyCount_] = {static_cast<uint16_t>(used_), static_cast<uint8_t>(name.size())};
    memcpy(bytes_.get() + used_, name.data(), name.size());
    used_ += name.size();
    id = ++familyCount_;
    return Result::Ok;
  }
  Result addFace(uint8_t familyId, uint8_t style, std::string_view base, std::string_view source) {
    if (!familyId || familyId > familyCount_ || style > 3 || source.empty() ||
        base.find('\0') != std::string_view::npos || source.find('\0') != std::string_view::npos)
      return Result::Invalid;
    if (base.size() > MAX_PATH || source.size() > MAX_PATH - base.size() || faceCount_ == MAX_FACES)
      return Result::Limit;
    const size_t size = base.size() + source.size();
    const auto result = reserve(size);
    if (result != Result::Ok) return result;
    faces_[faceCount_] = {static_cast<uint16_t>(used_), static_cast<uint8_t>(size), familyId, style};
    if (!base.empty()) memcpy(bytes_.get() + used_, base.data(), base.size());
    memcpy(bytes_.get() + used_ + base.size(), source.data(), source.size());
    used_ += size;
    ++faceCount_;
    return Result::Ok;
  }

 private:
  struct Name {
    uint16_t offset = 0;
    uint8_t length = 0;
  };
  static char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }
  Result reserve(size_t additional) {
    if (additional > MAX_BYTES - used_) return Result::Limit;
    const size_t needed = used_ + additional;
    if (needed <= capacity_) return Result::Ok;
    size_t capacity = capacity_ ? capacity_ : 64;
    while (capacity < needed) capacity = capacity > MAX_BYTES / 2 ? MAX_BYTES : capacity * 2;
    std::unique_ptr<char[]> next(new (std::nothrow) char[capacity]);
    if (!next) return Result::OutOfMemory;
    if (used_) memcpy(next.get(), bytes_.get(), used_);
    bytes_ = std::move(next);
    capacity_ = capacity;
    return Result::Ok;
  }

  std::array<Name, MAX_FAMILIES> families_{};
  std::array<Face, MAX_FACES> faces_{};
  std::unique_ptr<char[]> bytes_;
  size_t used_ = 0;
  size_t capacity_ = 0;
  uint8_t familyCount_ = 0;
  uint8_t faceCount_ = 0;
};
