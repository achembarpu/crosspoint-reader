"""Run with python3 test/test_clipping_highlight_planes.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()
fill = "const auto fillHighlight =" + source.split("const auto fillHighlight =", 1)[1].split("\n  uint16_t pageWordIndex", 1)[0]
render = "auto renderGrayscalePass =" + source.split("auto renderGrayscalePass =", 1)[1].split("\n\n  if (pageHasImagesNeedingDecode)", 1)[0]
pair_condition = "grayPlanes && " + source.split("if (grayPlanes && ", 1)[1].split(") {", 1)[0]
harness = r"""
#include <cassert>
#include <memory>
#include <optional>
#include <string>
struct BoardConfig {
  static inline bool a4 = false;
  static bool isEegoA4() { return a4; }
};
enum class Color { LightGray };
struct GfxRenderer {
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  RenderMode mode = BW;
  unsigned dots = 0, ditherRects = 0;
  RenderMode getRenderMode() const { return mode; }
  void drawPixel(int x, int y, bool state) {
    assert((x & 1) == 0 && (y & 1) == 0 && !state);
    ++dots;
  }
  void fillRectDither(int, int, int, int, Color) { ++ditherRects; }
};
int main() {
  GfxRenderer renderer;
""" + fill + r"""
  for (bool a4 : {false, true}) {
    BoardConfig::a4 = a4;
    for (auto mode : {GfxRenderer::BW, GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
      renderer.mode = mode;
      renderer.dots = renderer.ditherRects = 0;
      fillHighlight(1, 1, 4, 4);
      // A4 highlights are light gray: dots go in the MSB plane only.
      assert(renderer.dots == (a4 && mode == GfxRenderer::GRAYSCALE_MSB ? 4u : 0u));
      assert(renderer.ditherRects == (a4 && mode != GfxRenderer::BW ? 0u : 1u));
    }
  }
  int order = 0;
  struct Page {
    int& order;
    bool images = false;
    bool hasImages() const { return images; }
    void render(GfxRenderer&, int, int, int) { assert(++order == 2); }
    void renderImages(GfxRenderer&, int, int, int) { assert(++order == 2); }
  };
  Page page{order};
  bool grayPlanes = true;
  [[maybe_unused]] bool drewClippingHighlights = true;
  auto usePairedPass = [&] { return """ + pair_condition + r"""; };
  BoardConfig::a4 = true;
  assert(!usePairedPass());
  drewClippingHighlights = false;
  assert(usePairedPass());
  BoardConfig::a4 = false;
  drewClippingHighlights = true;
  assert(usePairedPass());
  page.images = true;
  assert(!usePairedPass());
  page.images = false;
  grayPlanes = false;
  assert(!usePairedPass());
  const int fontId = 0, orientedMarginTop = 0, orientedMarginLeft = 0;
  const bool absoluteImageGrayscale = false;
  bool needsTextGrayscale = true;
  std::optional<std::string> chapterTitle;
  auto drawClippingHighlights = [&](const Page&, int, int, int) { assert(++order == 1); };
  auto renderStatusBar = [&](std::optional<std::string>*) { assert(++order == 3); };
""" + render + r"""
  BoardConfig::a4 = true;
  renderGrayscalePass();
  assert(order == 3);
  order = 0;
  needsTextGrayscale = false;
  renderGrayscalePass();
  assert(order == 3);
}
"""
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "highlight.cpp"
    executable = Path(directory) / "highlight"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)

# Exercise the production full-buffer scheduling against the previous banded
# reference. The fake target implements the renderer's physical-row clipping;
# the glyph bitmap suite independently checks the real packed rasterizer.
plane_render = "auto renderPlaneToBuffer =" + source.split("auto renderPlaneToBuffer =", 1)[1].split(
    "\n\n    constexpr size_t PLANE_BUF_HEADROOM", 1
)[0]
plane_harness = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

struct GfxRenderer {
  enum RenderMode { GRAYSCALE_LSB, GRAYSCALE_MSB };
  int width, height, stride, orientation, origin = 0, rows = 0, passes = 0;
  uint8_t* target = nullptr;
  RenderMode mode = GRAYSCALE_LSB;
  void setRenderMode(RenderMode value) { mode = value; }
  void beginStripTarget(uint8_t* data, int first, int count) {
    assert(data && first >= 0 && count > 0 && first + count <= height);
    target = data; origin = first; rows = count; ++passes;
  }
  void clearScreen(uint8_t color) { std::memset(target, color, stride * rows); }
  void endStripTarget() { target = nullptr; }
  void pixel(int x, int y, bool black) {
    int px = 0, py = 0;
    switch (orientation) {
      case 0: px = y; py = height - 1 - x; break;
      case 1: px = width - 1 - x; py = height - 1 - y; break;
      case 2: px = width - 1 - y; py = x; break;
      default: px = x; py = y; break;
    }
    if (px < 0 || px >= width || py < origin || py >= origin + rows) return;
    uint8_t& byte = target[(py - origin) * stride + px / 8];
    const uint8_t bit = 0x80 >> (px % 8);
    if (black) byte &= static_cast<uint8_t>(~bit); else byte |= bit;
  }
  void paintPage() {
    const int logicalWidth = (orientation == 0 || orientation == 2) ? height : width;
    const int logicalHeight = (orientation == 0 || orientation == 2) ? width : height;
    for (int y = 0; y < logicalHeight; ++y) {
      for (int x = 0; x < logicalWidth; ++x) {
        // Distinct text-like strokes, overlapping decorations, and an image
        // region that straddles band boundaries.
        if ((x * 13 + y * 7) % 23 < (mode == GRAYSCALE_LSB ? 3 : 6)) pixel(x, y, false);
        if (x > 3 && y > 5 && x < logicalWidth / 2 && y < logicalHeight / 3 && (x + y) % 17 == 0)
          pixel(x, y, true);
      }
    }
  }
};

void check(int width, int height, int orientation, bool lsbPlane) {
  constexpr int STRIP_ROWS = 80;
  constexpr bool absoluteImageGrayscale = false;
  const int gh = height, gwBytes = width / 8;
  const size_t planeBytes = static_cast<size_t>(gwBytes) * gh;
  std::vector<uint8_t> actual(planeBytes + 32, 0xa5), expected(planeBytes + 32, 0xa5);
  GfxRenderer renderer{width, height, gwBytes, orientation};
  auto renderGrayscalePass = [&] { renderer.paintPage(); };
""" + plane_render + r"""
  renderPlaneToBuffer(lsbPlane, actual.data() + 16);
  const int actualPasses = renderer.passes;
  renderer.passes = 0;
  renderer.setRenderMode(lsbPlane ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
  for (int y = 0; y < gh; y += STRIP_ROWS) {
    const int rows = std::min(gh - y, STRIP_ROWS);
    renderer.beginStripTarget(expected.data() + 16 + static_cast<size_t>(y) * gwBytes, y, rows);
    renderer.clearScreen(0);
    renderer.paintPage();
    renderer.endStripTarget();
  }
  assert(actual == expected);
  const int expectedPasses = planeBytes <= 65536 ? 1 : (gh + STRIP_ROWS - 1) / STRIP_ROWS;
  assert(actualPasses == expectedPasses);
}
int main() {
  for (int orientation = 0; orientation < 4; ++orientation)
    for (bool lsb : {false, true}) {
      check(800, 480, orientation, lsb);  // Picco: six passes reduced to one
      check(1024, 512, orientation, lsb); // exactly 64 KiB
      check(1024, 514, orientation, lsb); // larger planes keep bands
    }
}
"""
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "full_plane.cpp"
    executable = Path(directory) / "full_plane"
    cpp.write_text(plane_harness)
    subprocess.run(["c++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Clipping and grayscale plane regression checks passed")
