#!/usr/bin/env python3
"""Exercise the production BMP blitter with clipped sequential rows."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "lib/GfxRenderer/GfxRenderer.cpp").read_text()
body = "bool GfxRenderer::drawBitmap(" + source.split("bool GfxRenderer::drawBitmap(", 1)[1].split(
    "\nbool GfxRenderer::drawBitmap1Bit(", 1)[0]
harness = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>
#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)
template <class T> auto makeUniqueNoThrow(size_t n) { return std::make_unique<T>(n); }
enum class BmpReaderError { Ok, Failed };
struct Bitmap {
  bool topDown = false;
  mutable int current = 0;
  int failAt = -1;
  bool is1Bit() const { return false; }
  bool hasGreyscale() const { return true; }
  bool isTopDown() const { return topDown; }
  int getWidth() const { return 1; }
  int getHeight() const { return 4; }
  int getRowBytes() const { return 1; }
  BmpReaderError readNextRow(uint8_t* out, uint8_t*) const {
    if (current == failAt) return BmpReaderError::Failed;
    ++current;
    *out = 0;
    return BmpReaderError::Ok;
  }
};
struct FontCache { bool isScanning() const { return false; } };
struct GrayPixel { bool write; bool black; };
GrayPixel grayPlanePixel(uint8_t, bool, bool) { return {true, true}; }
class GfxRenderer {
 public:
  enum Mode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  FontCache* fontCacheManager_ = nullptr;
  Mode renderMode = BW;
  bool absoluteGrayPlanes = false;
  mutable std::vector<int> rows;
  bool drawBitmap(const Bitmap&, int, int, int, int, float, float, bool) const;
  bool drawBitmap1Bit(const Bitmap&, int, int, int, int) const { return false; }
  int getScreenHeight() const { return 3; }
  int getScreenWidth() const { return 3; }
  void drawPixel(int, int y, bool = true) const { rows.push_back(y); }
  void preserveImagePolarity(int, int, int, int) const {}
};
''' + body + r'''
int main() {
  GfxRenderer renderer;
  Bitmap bottom;
  assert(renderer.drawBitmap(bottom, 0, 1, 0, 0, 0, 0, false));
  assert((renderer.rows == std::vector<int>{2, 1}));
  assert(bottom.current == 4);
  renderer.rows.clear();
  Bitmap top;
  top.topDown = true;
  assert(renderer.drawBitmap(top, 0, 1, 0, 0, 0, 0, false));
  assert((renderer.rows == std::vector<int>{1, 2}));
  assert(top.current == 2);
  Bitmap broken;
  broken.failAt = 0;
  assert(!renderer.drawBitmap(broken, 0, 1, 0, 0, 0, 0, false));
}
'''
with tempfile.TemporaryDirectory(prefix="bitmap-clipping-") as temp:
    cpp = Path(temp) / "test.cpp"
    exe = Path(temp) / "test"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
