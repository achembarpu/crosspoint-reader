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

struct FaceResult {
  Status status = Status::Invalid;
  uint8_t face = 0xff;
};

// The current renderer requests regular (400) or bold (700), and upright or
// italic. Follow CSS weight matching order within the preferred slant, then
// try the other slant for synthesis. Equal ranks retain source order.
inline unsigned weightRank(uint16_t weight, uint16_t target) {
  if (target == 400) {
    if (weight >= 400 && weight <= 500) return weight - 400;
    if (weight < 400) return 101 + 400 - weight;
    return 501 + weight - 500;
  }
  return weight >= 700 ? weight - 700 : 301 + 700 - weight;
}

template <typename Load>
FaceResult selectFace(const PublisherFontTable& table, uint8_t family, uint8_t requestedStyle, Load load) {
  if (!family || family > table.familyCount() || requestedStyle > 3) return {};
  const uint16_t target = (requestedStyle & 1) ? 700 : 400;
  uint32_t attempted = 0;
  for (uint8_t pass = 0; pass < table.faceCount(); ++pass) {
    uint8_t best = 0xff;
    unsigned bestRank = ~0u;
    for (uint8_t i = 0; i < table.faceCount(); ++i) {
      if (attempted & (uint32_t(1) << i)) continue;
      const auto& face = *table.face(i);
      if (face.family != family) continue;
      const unsigned rank = ((face.style ^ requestedStyle) & 2 ? 2048u : 0u) + weightRank(face.weight, target);
      if (rank < bestRank) { best = i; bestRank = rank; }
    }
    if (best == 0xff) break;
    attempted |= uint32_t(1) << best;
    switch (load(best)) {
      case Attempt::Ready: return {Status::Selected, best};
      case Attempt::Missing:
      case Attempt::Unsupported: break;
      case Attempt::Unavailable: return {Status::Unavailable, 0xff};
      default: return {};
    }
  }
  return {Status::ReaderDefault, 0xff};
}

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
