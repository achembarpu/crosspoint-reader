#pragma once

#include <cstddef>
#include <cstdint>

struct EpubSignature {
  uint8_t bytes[4]{};
  size_t size = 0;
  void add(const uint8_t* data, size_t length) {
    while (size < sizeof(bytes) && length--) bytes[size++] = *data++;
  }
  bool valid() const { return size == 4 && bytes[0] == 'P' && bytes[1] == 'K' && bytes[2] == 3 && bytes[3] == 4; }
};
