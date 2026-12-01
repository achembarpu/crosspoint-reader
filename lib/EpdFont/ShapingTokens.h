#pragma once

#include <cstdint>

// Shaped text travels through the renderer as ordinary UTF-8 made of
// private-use "tokens", so every draw, measure and prewarm path keeps working
// on codepoint strings:
//
//   * Glyph     U+F0000 + glyph ID   a glyph chosen by the shaper. Fonts that
//               shape resolve it to a separate font index (.cpfont) or
//               rasterize g directly (TTF).
//   * Advance   U+FE000 + advance    the glyph that follows advances by this
//               12.4 fixed-point amount instead of its own advanceX.
//   * Offset    U+100000 + (dx, dy)  the glyph that follows is drawn this many
//               whole pixels right/down of the pen (int8 each); the pen itself
//               does not move.
//
// All three lie in the supplementary private-use planes (U+F0000-U+10FFFF).
// A noncharacter escape before a literal private-use character distinguishes
// it from a token in a mixed shaped stream. Glyph keys used for font lookup
// live above Unicode and never appear in serialized UTF-8.
// The cpfont converter mirrors the token and internal glyph-key bases.
namespace shaping {

enum class TextMode : uint8_t { Literal, Shaped, GlyphTokens };

constexpr uint32_t GLYPH_TOKEN_BASE = 0xF0000;
constexpr uint32_t GLYPH_TOKEN_MAX_GID = 0xDFFF;
constexpr uint32_t ADVANCE_TOKEN_BASE = 0xFE000;
constexpr uint32_t ADVANCE_TOKEN_MAX = 0x1FFD;
constexpr uint32_t OFFSET_TOKEN_BASE = 0x100000;
constexpr uint32_t LITERAL_ESCAPE = 0xFFFFE;
constexpr uint32_t GLYPH_KEY_BASE = 0x110000;

constexpr bool isGlyphToken(const uint32_t cp) {
  return cp >= GLYPH_TOKEN_BASE && cp <= GLYPH_TOKEN_BASE + GLYPH_TOKEN_MAX_GID;
}
constexpr uint32_t glyphTokenId(const uint32_t cp) { return cp - GLYPH_TOKEN_BASE; }
constexpr uint32_t glyphToken(const uint32_t gid) { return GLYPH_TOKEN_BASE + gid; }
constexpr uint32_t glyphKey(const uint32_t token) { return GLYPH_KEY_BASE + glyphTokenId(token); }
constexpr bool isGlyphKey(const uint32_t cp) {
  return cp >= GLYPH_KEY_BASE && cp <= GLYPH_KEY_BASE + GLYPH_TOKEN_MAX_GID;
}
constexpr uint32_t tokenForGlyphKey(const uint32_t key) { return GLYPH_TOKEN_BASE + key - GLYPH_KEY_BASE; }
constexpr uint32_t glyphIdForKey(const uint32_t key) { return key - GLYPH_KEY_BASE; }

constexpr bool isAdvanceToken(const uint32_t cp) {
  return cp >= ADVANCE_TOKEN_BASE && cp <= ADVANCE_TOKEN_BASE + ADVANCE_TOKEN_MAX;
}
constexpr uint16_t advanceTokenValue(const uint32_t cp) { return static_cast<uint16_t>(cp - ADVANCE_TOKEN_BASE); }
constexpr uint32_t advanceToken(const int32_t advance12_4) {
  if (advance12_4 < 0) return ADVANCE_TOKEN_BASE;
  const auto value = static_cast<uint32_t>(advance12_4);
  return ADVANCE_TOKEN_BASE + (value > ADVANCE_TOKEN_MAX ? ADVANCE_TOKEN_MAX : value);
}

constexpr bool isOffsetToken(const uint32_t cp) { return cp >= OFFSET_TOKEN_BASE && cp <= OFFSET_TOKEN_BASE + 0xFFFF; }
constexpr int offsetTokenDx(const uint32_t cp) { return static_cast<int8_t>((cp >> 8) & 0xFF); }
constexpr int offsetTokenDy(const uint32_t cp) { return static_cast<int8_t>(cp & 0xFF); }
constexpr uint32_t offsetToken(const int dx, const int dy) {
  const auto clamp8 = [](const int v) { return v < -128 ? -128 : v > 127 ? 127 : v; };
  return OFFSET_TOKEN_BASE | (static_cast<uint32_t>(static_cast<uint8_t>(clamp8(dx))) << 8) |
         static_cast<uint8_t>(clamp8(dy));
}

// Advance and offset tokens modify the next glyph; they have no glyph of their own.
constexpr bool isPositionToken(const uint32_t cp) { return isAdvanceToken(cp) || isOffsetToken(cp); }

// The planes every token lies in.
constexpr bool inTokenPlanes(const uint32_t cp) { return cp >= GLYPH_TOKEN_BASE; }

// Position tokens waiting for the next glyph.
struct PendingGlyph {
  int32_t advanceFP = -1;  // 12.4 advance chosen by the shaper; -1 = the glyph's own
  int dx = 0;
  int dy = 0;
  bool literalNext = false;
  bool literal = false;

  // Absorbs control tokens, and marks an escaped codepoint as literal.
  bool consume(const uint32_t cp) {
    literal = literalNext;
    if (literalNext) {
      literalNext = false;
      return false;
    }
    if (cp == LITERAL_ESCAPE) {
      literalNext = true;
      return true;
    }
    if (isAdvanceToken(cp)) {
      advanceFP = advanceTokenValue(cp);
      return true;
    }
    if (isOffsetToken(cp)) {
      dx = offsetTokenDx(cp);
      dy = offsetTokenDy(cp);
      return true;
    }
    return false;
  }
  bool isGlyph(const uint32_t cp) const { return !literal && isGlyphToken(cp); }
  int32_t advanceOr(const int32_t ownAdvanceFP) const { return advanceFP >= 0 ? advanceFP : ownAdvanceFP; }
  void reset() { *this = PendingGlyph{}; }
};

}  // namespace shaping
