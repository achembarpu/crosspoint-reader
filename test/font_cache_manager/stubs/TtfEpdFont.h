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
  bool addCoverage(const char* text, uint8_t style, bool (*shouldYield)(const void*) = nullptr,
                   const void* context = nullptr, bool glyphTokens = false) {
    ++prewarms;
    lastGlyphTokens = glyphTokens;
    lastStyle = style;
    for (; *text != '\0'; ++text) {
      if (shouldYield && shouldYield(context)) return false;
      ++warmedGlyphs;
    }
    return true;
  }
  unsigned clears = 0;
  unsigned scopeFinishes = 0;
  unsigned releases = 0;
  unsigned prewarms = 0;
  unsigned warmedGlyphs = 0;
  uint8_t lastStyle = 0;
  bool retryNextFrame = false;
  bool lastGlyphTokens = false;
};
