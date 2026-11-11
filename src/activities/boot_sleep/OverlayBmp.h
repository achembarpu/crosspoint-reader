#pragma once

#include <cstdint>

class HalFile;

struct OverlayBmpInfo {
  int width = 0;
  int height = 0;
  bool topDown = false;
  uint32_t dataOffset = 0;
  uint32_t rowBytes = 0;
};

// Accept 32-bit BMPs using the same validated header as the bitmap decoder.
bool parseOverlayBmpHeader(HalFile& file, OverlayBmpInfo& info, bool logErrors);
