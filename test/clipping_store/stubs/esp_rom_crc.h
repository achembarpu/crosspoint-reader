#pragma once
#include <cstddef>
#include <cstdint>
inline uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t* bytes, uint32_t length) {
  crc = ~crc;
  while (length--) {
    crc ^= *bytes++;
    for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}
