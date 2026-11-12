#pragma once

#include <EpdFontFamily.h>

namespace glyphRenderLookup {
struct Result {
  const EpdGlyph* glyph;
  bool solid;
};

// On-demand fonts can recover from a transient load failure on the second
// lookup. Built-in fonts have stable lookup results and can reuse the first.
inline Result forDrawing(const EpdFontFamily& font, const EpdFontData& data, uint32_t cp, EpdFontFamily::Style style,
                         const EpdGlyph* resolved, bool solid, EpdGlyph& retryFallback) {
  if (data.glyphMissHandler || data.coverageHandler) {
    const EpdGlyph* retry = font.getGlyphMetrics(cp, retryFallback, style);
    return {retry, retry == &retryFallback};
  }
  return {resolved, solid};
}
}  // namespace glyphRenderLookup
