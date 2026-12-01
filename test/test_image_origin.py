#!/usr/bin/env python3
"""Check production image blit origins against the physical rotation."""

import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "lib/GfxRenderer/GfxRenderer.cpp").read_text()
rotation = "static inline void rotateCoordinates(" + source.split("static inline void rotateCoordinates(", 1)[1].split(
    "\n// Output of screenRectToAlignedMemRect", 1)[0]
draw = "void GfxRenderer::drawImage(" + source.split("void GfxRenderer::drawImage(", 1)[1].split(
    "\nvoid GfxRenderer::drawIcon(", 1)[0]

program = r"""
#include <cassert>
#include <cstdint>
#include <initializer_list>
struct Display {
  mutable uint16_t x = 0, y = 0, width = 0, height = 0;
  void drawImage(const uint8_t*, uint16_t a, uint16_t b, uint16_t c, uint16_t d) const {
    x = a; y = b; width = c; height = d;
  }
};
struct GfxRenderer {
  enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };
  Orientation orientation;
  uint16_t panelWidth = 800, panelHeight = 480;
  Display display;
  void drawImage(const uint8_t[], int, int, int, int) const;
};
""" + rotation + draw + r"""
int main() {
  uint8_t pixel = 0;
  for (auto orientation : {GfxRenderer::Portrait, GfxRenderer::LandscapeClockwise,
                           GfxRenderer::PortraitInverted, GfxRenderer::LandscapeCounterClockwise}) {
    GfxRenderer renderer{orientation};
    renderer.drawImage(&pixel, 10, 20, 1, 1);
    const uint16_t xs[] = {20, 789, 779, 10};
    const uint16_t ys[] = {469, 459, 10, 20};
    assert(renderer.display.x == xs[orientation] && renderer.display.y == ys[orientation]);
    renderer.drawImage(&pixel, 10, 20, 8, 6);
    const uint16_t wideX[] = {20, 782, 772, 10};
    const uint16_t wideY[] = {464, 454, 10, 20};
    assert(renderer.display.x == wideX[orientation] && renderer.display.y == wideY[orientation]);
    assert(renderer.display.width == 8 && renderer.display.height == 6);
    const int edgeX[] = {479, 799, 0, 0};
    const int edgeY[] = {0, 479, 799, 0};
    renderer.drawImage(&pixel, edgeX[orientation], edgeY[orientation], 1, 1);
    assert(renderer.display.x == 0 && renderer.display.y == 0);
  }
}
"""

with tempfile.TemporaryDirectory(prefix="image-origin-") as temp:
    cpp, executable = Path(temp) / "test.cpp", Path(temp) / "test"
    cpp.write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
