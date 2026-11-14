#pragma once

#include <cstdint>

#ifndef CROSSPOINT_VECTOR_FONTS
#define CROSSPOINT_VECTOR_FONTS 1
#endif

class TtfEpdFont {
 public:
  void clearCache() { ++clears; }
  bool beginRenderFrame() { return retryNextFrame; }
  void finishRenderScope() { ++scopeFinishes; }
  void releaseResidentCaches() { ++releases; }
  bool addCoverage(const char*, uint8_t style) {
    ++prewarms;
    lastStyle = style;
    return true;
  }
  unsigned clears = 0;
  unsigned scopeFinishes = 0;
  unsigned releases = 0;
  unsigned prewarms = 0;
  uint8_t lastStyle = 0;
  bool retryNextFrame = false;
};
