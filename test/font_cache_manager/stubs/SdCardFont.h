#pragma once

#include <cstdint>
#include <ShapingTokens.h>
#include <cstdio>
#include <cstring>

class SdCardFont {
 public:
  struct PrewarmCall {
    char text[32] = {};
    size_t textLength = 0;
    uint8_t styleMask = 0;
    bool accumulate = true;
    shaping::TextMode mode = shaping::TextMode::Literal;
  };

  void clearCache() {}
  void releaseResidentCaches() {}
  int prewarm(const char* text, uint8_t styleMask, bool, bool, bool accumulate,
              shaping::TextMode mode = shaping::TextMode::Literal) {
    auto& call = prewarmCalls[prewarmCallCount++];
    std::snprintf(call.text, sizeof(call.text), "%s", text);
    call.textLength = std::strlen(text);
    call.styleMask = styleMask;
    call.accumulate = accumulate;
    call.mode = mode;
    return 0;
  }
  uint8_t resolveStyle(uint8_t style) const { return resolvedStyles[style & 0x03]; }
  void logStats(const char*) {}
  void resetStats() {}

  PrewarmCall prewarmCalls[4] = {};
  int prewarmCallCount = 0;
  uint8_t resolvedStyles[4] = {0, 1, 2, 3};
};
