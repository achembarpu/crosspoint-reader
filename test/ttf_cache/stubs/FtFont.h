#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace ttfTest {
inline std::array<unsigned, 65536> rasterCalls{};
inline int rasterFailures = 0;
inline int metricsFailures = 0;
inline int initFailures = 0;
inline unsigned initAttempts = 0;
inline int kerningFailures = 0;
inline uint32_t largeGlyph = 0;
inline uint32_t alwaysFailGlyph = 0;
inline bool probeStreamCmap = false;
inline bool probeStreamInit = false;
inline bool probeStreamLigature = false;
inline bool probeStreamRaster = false;
inline bool probeStreamKern = false;
inline uint32_t fullBufferGlyph = 0;
inline size_t liveBytes = 0;
inline size_t allocations = 0;
}  // namespace ttfTest
namespace freeink::font {
struct GlyphBitmap {
  const uint8_t* pixels;
  uint16_t width, height;
  int16_t xoff, yoff, advance;
};
class FtFont {
 public:
  using GlyphId = uint32_t;
  using ReadFn = unsigned long (*)(void*, unsigned long, unsigned char*, unsigned long);
  struct GlyphMetrics {
    int32_t advance26_6 = 0;
    int16_t left = 0, top = 0;
    uint16_t width = 0, height = 0;
  };
  struct LineMetrics {
    int32_t ascender26_6 = 0, descender26_6 = 0, height26_6 = 0;
  };
  enum class HintingMode : uint8_t { Auto };
  struct RenderOptions {
    HintingMode hinting{};
    bool stemDarkening = false;
  };
  bool init(const uint8_t*, uint32_t, uint16_t, int, bool) {
    read_ = nullptr;
    return initFace();
  }
  bool initStream(ReadFn read, void* ctx, unsigned long, uint16_t, int, bool) {
    read_ = read;
    readCtx_ = ctx;
    if (ttfTest::probeStreamInit) probeRead();
    return initFace();
  }
  void deinit() {}
  bool setRenderOptions(const RenderOptions&) { return true; }
  void setGposByteBudget(size_t) {}
  void setGsubByteBudget(size_t) {}
  GlyphId ligatureGlyphId(const uint32_t*, unsigned) {
    if (ttfTest::probeStreamLigature) probeRead();
    return 0;
  }
  void releaseLigatureTable() {}
  bool hasGlyph(uint32_t cp) const { return glyphId(cp) != 0; }
  GlyphId glyphId(uint32_t cp) const {
    if (ttfTest::probeStreamCmap && read_) {
      unsigned char byte = 0;
      if (read_(readCtx_, 0, &byte, 1) != 1) return 0;
    }
    if (cp == 0xF0002) return 7;
    return cp > 0 && cp < 65536 ? cp : 0;
  }
  bool lineMetrics26_6(uint32_t, LineMetrics& out) {
    out = {640, -128, 768};
    return true;
  }
  int16_t ascent(uint16_t) { return 10; }
  int16_t lineHeight(uint16_t) { return 12; }
  bool metricsGlyph26_6(GlyphId, uint32_t, GlyphMetrics& out) {
    if (ttfTest::metricsFailures > 0) {
      --ttfTest::metricsFailures;
      return false;
    }
    out.advance26_6 = 408;
    return true;
  }
  const GlyphBitmap* rasterizeGlyph26_6(GlyphId glyph, uint32_t) {
    if (glyph < ttfTest::rasterCalls.size()) ++ttfTest::rasterCalls[glyph];
    if (ttfTest::probeStreamRaster && !probeRead()) return nullptr;
    if (glyph == ttfTest::alwaysFailGlyph) return nullptr;
    if (ttfTest::rasterFailures > 0) {
      --ttfTest::rasterFailures;
      return nullptr;
    }
    static std::array<uint8_t, 120 * 160> pixels = [] {
      std::array<uint8_t, 120 * 160> p{};
      p.fill(255);
      return p;
    }();
    const bool large = glyph == ttfTest::largeGlyph;
    const bool full = glyph == ttfTest::fullBufferGlyph;
    bitmap_ = {pixels.data(),
               static_cast<uint16_t>(large ? 120 : (full ? 128 : 4)),
               static_cast<uint16_t>(large ? 160 : (full ? 128 : 4)),
               0,
               -3,
               6};
    return &bitmap_;
  }
  int32_t kerning26_6(uint32_t, uint32_t, uint32_t) {
    if (ttfTest::probeStreamKern && !probeRead()) return 0;
    if (ttfTest::kerningFailures > 0) {
      --ttfTest::kerningFailures;
      return 0;
    }
    return 64;
  }

 private:
  bool probeRead() const {
    if (!read_) return true;
    unsigned char byte = 0;
    return read_(readCtx_, 0, &byte, 1) == 1;
  }
  static bool initFace() {
    ++ttfTest::initAttempts;
    if (ttfTest::initFailures > 0) {
      --ttfTest::initFailures;
      return false;
    }
    return true;
  }
  GlyphBitmap bitmap_{};
  ReadFn read_ = nullptr;
  void* readCtx_ = nullptr;
};
}  // namespace freeink::font
