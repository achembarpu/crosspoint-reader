#pragma once

#include <algorithm>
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
  static constexpr size_t MAX_CHOICES = 63;
  static constexpr size_t MAX_ALTERNATIVES = 8;
  static constexpr size_t MAX_NAME = 255;
  static constexpr size_t MAX_PATH = 255;
  static constexpr size_t MAX_BYTES = 12 * 1024;
  enum class Result : uint8_t { Ok, Invalid, Limit, OutOfMemory };
  struct Face {
    uint16_t offset = 0;
    uint8_t length = 0;
    uint8_t baseLength = 0;
    uint8_t family = 0;
    uint8_t style = 0;
    uint16_t weight = 400;
  };

  uint8_t familyCount() const { return familyCount_; }
  uint8_t faceCount() const { return faceCount_; }
  uint8_t choiceCount() const { return choiceCount_; }
  size_t usedBytes() const { return used_; }
  size_t capacityBytes() const { return capacity_; }
  std::string_view family(uint8_t id) const {
    if (!id || id > familyCount_) return {};
    const auto offset = families_[id - 1];
    return {bytes_.get() + offset + 1, static_cast<uint8_t>(bytes_[offset])};
  }
  const Face* face(size_t index) const { return index < faceCount_ ? &faces_[index] : nullptr; }
  std::string_view path(const Face& face) const {
    if (!bytes_ || face.offset > used_ || face.length > used_ - face.offset) return {};
    return {bytes_.get() + face.offset, face.length};
  }
  std::string_view base(const Face& face) const {
    const auto joined = path(face);
    if (face.baseLength > joined.size()) return {};
    return joined.substr(0, face.baseLength);
  }
  std::string_view source(const Face& face) const {
    const auto joined = path(face);
    if (face.baseLength > joined.size()) return {};
    return joined.substr(face.baseLength);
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
    const auto result = reserve(name.size() + 1);
    if (result != Result::Ok) return result;
    families_[familyCount_] = static_cast<uint16_t>(used_);
    bytes_[used_++] = static_cast<char>(name.size());
    memcpy(bytes_.get() + used_, name.data(), name.size());
    used_ += name.size();
    id = ++familyCount_;
    return Result::Ok;
  }
  Result internChoice(const uint8_t* families, uint8_t count, uint8_t& id) {
    id = 0;
    if (!families || count < 2 || count > MAX_ALTERNATIVES) return Result::Invalid;
    for (uint8_t i = 0; i < count; ++i)
      if (families[i] > familyCount_ || (!families[i] && i + 1 != count)) return Result::Invalid;
    for (uint8_t i = 0; i < choiceCount_; ++i) {
      if (choices_[i].count == count && memcmp(choices_[i].families.data(), families, count) == 0) {
        id = i + 1;
        return Result::Ok;
      }
    }
    if (choiceCount_ == MAX_CHOICES) return Result::Limit;
    if (choiceCount_ == choiceCapacity_) {
      const uint8_t capacity = choiceCapacity_ ? static_cast<uint8_t>(
          std::min<size_t>(MAX_CHOICES, static_cast<size_t>(choiceCapacity_) * 2)) : 4;
      auto next = std::unique_ptr<Choice[]>(new (std::nothrow) Choice[capacity]);
      if (!next) return Result::OutOfMemory;
      for (uint8_t i = 0; i < choiceCount_; ++i) next[i] = choices_[i];
      choices_ = std::move(next);
      choiceCapacity_ = capacity;
    }
    choices_[choiceCount_].count = count;
    memcpy(choices_[choiceCount_].families.data(), families, count);
    id = ++choiceCount_;
    return Result::Ok;
  }
  uint8_t choiceSize(uint8_t id) const { return id && id <= choiceCount_ ? choices_[id - 1].count : 0; }
  uint8_t choiceFamily(uint8_t id, uint8_t index) const {
    return id && id <= choiceCount_ && index < choices_[id - 1].count ? choices_[id - 1].families[index] : 0;
  }
  uint8_t selectFamily(uint8_t id) const {
    if (!id || id > familyCount_) return 0;
    for (uint8_t i = 0; i < faceCount_; ++i)
      if (faces_[i].family == id) return id;
    return 0;
  }
  uint8_t selectChoice(uint8_t id) const {
    if (!id || id > choiceCount_) return 0;
    const auto& choice = choices_[id - 1];
    for (uint8_t i = 0; i < choice.count; ++i) {
      if (!choice.families[i]) return 0;
      if (const auto family = selectFamily(choice.families[i])) return family;
    }
    return 0;
  }
  bool hasFace(uint8_t familyId, uint8_t style, std::string_view faceBase, std::string_view faceSource,
               uint16_t weight) const {
    for (uint8_t i = 0; i < faceCount_; ++i) {
      const auto& candidate = faces_[i];
      if (candidate.family == familyId && candidate.style == style && candidate.weight == weight &&
          base(candidate) == faceBase && source(candidate) == faceSource) return true;
    }
    return false;
  }
  Result addFace(uint8_t familyId, uint8_t style, std::string_view base, std::string_view source,
                 uint16_t weight = 0) {
    if (!weight) weight = (style & 1) ? 700 : 400;
    if (!familyId || familyId > familyCount_ || style > 3 || weight > 1000 || source.empty() ||
        base.find('\0') != std::string_view::npos || source.find('\0') != std::string_view::npos)
      return Result::Invalid;
    if (base.size() > MAX_PATH || source.size() > MAX_PATH - base.size() || faceCount_ == MAX_FACES)
      return Result::Limit;
    const size_t size = base.size() + source.size();
    const auto faceResult = reserveFace();
    if (faceResult != Result::Ok) return faceResult;
    const auto result = reserve(size);
    if (result != Result::Ok) return result;
    faces_[faceCount_] = {static_cast<uint16_t>(used_), static_cast<uint8_t>(size), static_cast<uint8_t>(base.size()),
                          familyId, style, weight};
    if (!base.empty()) memcpy(bytes_.get() + used_, base.data(), base.size());
    memcpy(bytes_.get() + used_ + base.size(), source.data(), source.size());
    used_ += size;
    ++faceCount_;
    return Result::Ok;
  }

 private:
  struct Choice {
    std::array<uint8_t, MAX_ALTERNATIVES> families{};
    uint8_t count = 0;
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

  Result reserveFace() {
    if (faceCount_ < faceCapacity_) return Result::Ok;
    const uint8_t capacity = faceCapacity_ ? static_cast<uint8_t>(faceCapacity_ * 2) : 4;
    auto next = std::unique_ptr<Face[]>(new (std::nothrow) Face[capacity]);
    if (!next) return Result::OutOfMemory;
    for (uint8_t i = 0; i < faceCount_; ++i) next[i] = faces_[i];
    faces_ = std::move(next);
    faceCapacity_ = capacity;
    return Result::Ok;
  }

  std::array<uint16_t, MAX_FAMILIES> families_{};
  std::unique_ptr<Face[]> faces_;
  std::unique_ptr<Choice[]> choices_;
  std::unique_ptr<char[]> bytes_;
  size_t used_ = 0;
  size_t capacity_ = 0;
  uint8_t familyCount_ = 0;
  uint8_t faceCount_ = 0;
  uint8_t faceCapacity_ = 0;
  uint8_t choiceCount_ = 0;
  uint8_t choiceCapacity_ = 0;
};
