#pragma once

#include <EpdFontFamily.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

class TtfEpdFont;

// Book-local IDs are only meaningful with the exact CSS generation that gave
// family indices their names. An occupied non-book ID always wins; no hash is
// ever treated as proof of family or source identity.
namespace publisherFontIds {
constexpr uint32_t PREFIX = 0x7f420000u;
constexpr uint32_t MASK = 0xffff0000u;
constexpr bool contains(int id) { return (static_cast<uint32_t>(id) & MASK) == PREFIX; }
constexpr int make(uint8_t family, uint8_t pointSize) {
  return family >= 1 && family <= 64 && pointSize >= 6 && pointSize <= 72
             ? static_cast<int>(PREFIX | (uint32_t(family) << 7) | pointSize) : 0;
}
constexpr uint8_t family(int id) { return static_cast<uint8_t>((static_cast<uint32_t>(id) >> 7) & 0x7f); }
constexpr uint8_t pointSize(int id) { return static_cast<uint8_t>(static_cast<uint32_t>(id) & 0x7f); }
constexpr bool valid(int id) { return contains(id) && make(family(id), pointSize(id)) == id; }
}  // namespace publisherFontIds

// Non-owning, allocation-free slots for a single active book. The caller must
// keep each owner and source alive until its slot is removed; layout/page pins
// are enforced by the owner. Five slots match the existing variant working-set
// budget, not a page-wide upper bound: a page can need more distinct fonts.
// A full registry must fail the layout safely, never evict or substitute.
class PublisherFontRegistry {
 public:
  using Generation = std::array<uint8_t, 16>;
  static constexpr size_t CAPACITY = 5;
  static_assert(std::is_nothrow_copy_constructible_v<EpdFontFamily>);
  enum class Result : uint8_t { Inserted, AlreadyOwned, Occupied, Full, Invalid };
  struct Entry {
    int id = 0;
    TtfEpdFont* owner = nullptr;
    std::optional<EpdFontFamily> family;
  };

  explicit PublisherFontRegistry(const Generation& generation) : generation_(generation) {}
  const Generation& generation() const { return generation_; }

  // `occupied` must cover all existing non-book renderer registrations, and
  // those registrations must also reject IDs held by this registry.
  Result insert(int id, TtfEpdFont* owner, const EpdFontFamily& family, bool occupied) {
    if (!publisherFontIds::valid(id) || !owner || !hasGeneration()) return Result::Invalid;
    if (occupied) return Result::Occupied;
    for (const auto& entry : entries_)
      if (entry.id == id) return entry.owner == owner ? Result::AlreadyOwned : Result::Occupied;
    for (auto& entry : entries_) {
      if (entry.id) continue;
      entry.family.emplace(family);
      entry.owner = owner;
      entry.id = id;
      return Result::Inserted;
    }
    return Result::Full;
  }
  const Entry* find(const Generation& generation, int id) const {
    if (generation != generation_ || !hasGeneration() || !publisherFontIds::valid(id)) return nullptr;
    for (const auto& entry : entries_)
      if (entry.id == id) return &entry;
    return nullptr;
  }
  bool remove(int id, const TtfEpdFont* owner) {
    for (auto& entry : entries_) {
      if (entry.id != id || !owner || entry.owner != owner) continue;
      entry.family.reset();
      entry.owner = nullptr;
      entry.id = 0;
      return true;
    }
    return false;
  }
  template <typename Visit>
  void forEach(Visit visit) const {
    for (const auto& entry : entries_) if (entry.id) visit(entry);
  }

 private:
  bool hasGeneration() const {
    for (uint8_t byte : generation_) if (byte) return true;
    return false;
  }
  Generation generation_;
  std::array<Entry, CAPACITY> entries_{};
};
