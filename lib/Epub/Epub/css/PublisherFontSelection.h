#pragma once

#include "PublisherFontTable.h"

// A source loader may skip a face only when absence or unsupported font data is
// established. I/O, decryption and allocation failures must stop the layout.
namespace publisherFontSelection {
enum class Attempt : uint8_t { Ready, Missing, Unsupported, Unavailable };
enum class Status : uint8_t { Selected, ReaderDefault, Unavailable, Invalid };
struct Result {
  Status status = Status::Invalid;
  uint8_t family = 0;
};

template <typename Load>
Result select(const PublisherFontTable& table, uint8_t family, uint8_t choice, Load load) {
  if (family > table.familyCount() || choice > table.choiceCount()) return {Status::Invalid, 0};
  const uint8_t count = choice ? table.choiceSize(choice) : 1;
  for (uint8_t i = 0; i < count; ++i) {
    const uint8_t candidate = choice ? table.choiceFamily(choice, i) : family;
    if (!candidate) return {Status::ReaderDefault, 0};
    if (!table.selectFamily(candidate)) continue;
    switch (load(candidate)) {
      case Attempt::Ready:
        return {Status::Selected, candidate};
      case Attempt::Missing:
      case Attempt::Unsupported:
        break;
      case Attempt::Unavailable:
        return {Status::Unavailable, 0};
      default:
        return {Status::Invalid, 0};
    }
  }
  return {Status::ReaderDefault, 0};
}
}  // namespace publisherFontSelection
