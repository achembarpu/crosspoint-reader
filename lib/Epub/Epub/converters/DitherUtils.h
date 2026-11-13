#pragma once

#include <stdint.h>

// 4x4 Bayer matrix for ordered dithering
inline const uint8_t bayer4x4[4][4] = {
    {0, 8, 2, 10},
    {12, 4, 14, 6},
    {3, 11, 1, 9},
    {15, 7, 13, 5},
};

// Quantize between the actual output levels (0, 85, 170, 255).
// Stateless: JPEG blocks may arrive in an order other than complete rows.
inline uint8_t applyBayerDither4Level(uint8_t gray, int x, int y) {
  const int level = gray / 85;
  const int remainder = gray - level * 85;
  const int threshold = 2 * bayer4x4[y & 3][x & 3] + 1;
  return level + (remainder * 32 > threshold * 85);
}

inline uint8_t quantize4Level(uint8_t gray) { return (static_cast<int>(gray) + 42) / 85; }
