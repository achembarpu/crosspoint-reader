#!/usr/bin/env python3
"""Check the real drawText setup with counted font lookups and fallback metrics."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "lib/GfxRenderer/GfxRenderer.cpp").read_text()
setup = source.split("void GfxRenderer::drawVisualText(", 1)[1].split(") const {", 1)[1].split(
    "  const auto& font = fontIt->second;", 1
)[0]

program = r"""
#include <cassert>
#include <cstdint>
#include <map>
#include <string>
namespace BidiUtils { enum class BidiBaseDir { LTR }; }
struct Data { int ascender, advanceY; };
struct EpdFontFamily {
  enum Style { REGULAR };
  Data data;
  const Data* getData(Style) const { return &data; }
};
struct FontMap {
  std::map<int, EpdFontFamily> fonts;
  mutable int finds = 0;
  auto find(int id) const { ++finds; return fonts.find(id); }
  auto end() const { return fonts.end(); }
};
struct Cache {
  bool scanning = false;
  int recorded = 0;
  bool isScanning() const { return scanning; }
  void recordText(const char*, int, EpdFontFamily::Style, bool) { ++recorded; }
};
static int logs = 0;
#define LOG_ERR(...) (++logs)
const char* resolveVisualText(const char* text, std::string&, BidiUtils::BidiBaseDir) { return text; }
struct Renderer {
  FontMap fontMap;
  Cache* fontCacheManager_ = nullptr;
  int redirect = -1;
  mutable int warmed = 0, outputY = -1;
  int resolveTextFontId(int id, const char*, EpdFontFamily::Style) const { return redirect < 0 ? id : redirect; }
  int getFontAscenderSize(int id) const {
    const auto it = fontMap.find(id);
    return it == fontMap.end() ? (++logs, 0) : it->second.getData(EpdFontFamily::REGULAR)->ascender;
  }
  int getLineHeight(int id) const {
    const auto it = fontMap.find(id);
    return it == fontMap.end() ? (++logs, 0) : it->second.getData(EpdFontFamily::REGULAR)->advanceY;
  }
  void ensureSdGlyphsResident(int, const char*, EpdFontFamily::Style, bool, bool) const { ++warmed; }
  void drawText(int fontId, int x, int y, const char* text, bool black, EpdFontFamily::Style style,
                BidiUtils::BidiBaseDir baseDir, int8_t tracking) const {
    if (!text || !*text) return;
    const int resolved = resolveTextFontId(fontId, text, style);
    drawVisualText(fontId, resolved, x, y, text, false, black, style, tracking);
    (void)baseDir;
  }
  void drawVisualText(int fontId, int resolvedFontId, int x, int y, const char* renderedText,
                      bool shapedText, bool black, EpdFontFamily::Style style, int8_t tracking) const {
""" + setup + r"""
    (void)x; (void)black; (void)tracking; (void)lastBaseX; (void)lastBaseLeft; (void)lastBaseWidth;
    (void)lastBaseTop; (void)prevAdvanceFP;
    outputY = yPos;
  }
};
int main() {
  Renderer r;
  r.fontMap.fonts.emplace(1, EpdFontFamily{{12, 20}});
  r.fontMap.fonts.emplace(2, EpdFontFamily{{17, 30}});
  r.drawText(1, 0, 40, "word", true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::LTR, 0);
  assert(r.fontMap.finds == 1 && r.outputY == 52 && r.warmed == 0);
  r.fontMap.finds = 0; r.redirect = 2;
  r.drawText(1, 0, 40, "word", true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::LTR, 0);
  assert(r.fontMap.finds == 3 && r.outputY == 52 && r.warmed == 1);
  r.fontMap.finds = 0; r.redirect = -1; logs = 0;
  r.drawText(99, 0, 40, "word", true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::LTR, 0);
  assert(r.fontMap.finds == 1 && logs == 2);
  Cache cache; cache.scanning = true; r.fontCacheManager_ = &cache; r.fontMap.finds = 0;
  r.drawText(1, 0, 40, "word", true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::LTR, 0);
  assert(r.fontMap.finds == 0 && cache.recorded == 1);
}
"""
with tempfile.TemporaryDirectory(prefix="render-font-lookup-") as directory:
    path = Path(directory)
    (path / "test.cpp").write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(path / "test.cpp"), "-o", str(path / "test")],
                   check=True)
    subprocess.run([str(path / "test")], check=True)
print("font lookup preserves baseline, fallback, missing-font and scan behavior")
