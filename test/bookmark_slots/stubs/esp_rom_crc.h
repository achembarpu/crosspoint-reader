#pragma once
#include <cstdint>

// Host implementation of the IDF little-endian CRC-32 API.
inline uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t* data, uint32_t len) {
  crc = ~crc;
  for (uint32_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}
