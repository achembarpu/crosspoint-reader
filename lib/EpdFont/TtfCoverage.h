#pragma once

#include <cstddef>
#include <cstdint>

namespace ttfCoverage {

// Pack FreeType's 8-bit coverage into the renderer's 25/50/75% 2-bit levels.
__attribute__((always_inline)) inline void packTwoBit(const uint8_t* pixels, size_t count, uint8_t* output) {
  size_t i = 0, out = 0;
  for (; count - i >= 4; i += 4) {
    output[out++] = static_cast<uint8_t>((pixels[i] & 0xc0) | ((pixels[i + 1] & 0xc0) >> 2) |
                                         ((pixels[i + 2] & 0xc0) >> 4) | ((pixels[i + 3] & 0xc0) >> 6));
  }
  if (i < count) {
    uint8_t packed = static_cast<uint8_t>(pixels[i++] & 0xc0);
    if (i < count) packed |= static_cast<uint8_t>((pixels[i++] & 0xc0) >> 2);
    if (i < count) packed |= static_cast<uint8_t>((pixels[i] & 0xc0) >> 4);
    output[out] = packed;
  }
}
}  // namespace ttfCoverage
