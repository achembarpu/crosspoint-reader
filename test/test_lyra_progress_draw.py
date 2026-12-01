"""Exercise the Lyra renderer's progress layout using its production draw code."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/components/themes/lyra/LyraTheme.cpp").read_text()
start = source.index("    const int smallLineHeight = renderer.getLineHeight(UI_10_FONT_ID);")
end = source.index("\n  } else {\n    drawEmptyRecents", start)
body = source[start:end]
harness = r'''
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>
#include "LyraProgressLayout.h"
constexpr int UI_10_FONT_ID = 10, UI_12_FONT_ID = 12;
struct EpdFontFamily { enum { BOLD = 1 }; };
struct Book { std::string author = "Author"; } book;
struct Renderer {
  std::vector<std::string> labels;
  int barY = -1, barWidth = -1, fillWidth = -1;
  int getLineHeight(int) { return 20; }
  int getTextWidth(int, const char*, int) { return 40; }
  void drawText(int, int, int, const char* text, bool, int = 0) { labels.emplace_back(text); }
  void drawRect(int, int y, int width, int) { barY = y; barWidth = width; }
  void fillRect(int, int, int width, int, bool black = true) { if (black) fillWidth = width; }
} renderer;
struct Metrics { int verticalSpacing = 16; };
namespace LyraMetrics { constexpr Metrics values{}; }
void paint(int progress, int textWidth, int tileHeight, int titleCount) {
  renderer.labels.clear(); renderer.barY = renderer.barWidth = renderer.fillWidth = -1;
  const int titleLineHeight = 30, tileY = 10, tileX = 0, hPaddingInSelection = 8, coverWidth = 100;
  const std::string author = book.author;
  const std::vector<std::string> titleLines(titleCount, "title");
''' + body + r'''
}
int main() {
  paint(-1, 150, 242, 3); assert(renderer.barY == -1 && renderer.labels.size() == 4);
  paint(0, 150, 242, 3); assert(renderer.labels.back() == "0%" && renderer.fillWidth == 0);
  paint(100, 150, 242, 3); assert(renderer.labels.back() == "100%" && renderer.fillWidth == 148);
  assert(renderer.barWidth == 150 && renderer.barY >= 18 && renderer.barY + 4 <= 244);
  paint(50, 39, 242, 3); assert(renderer.barY == -1 && renderer.labels.size() == 4);
  paint(50, 150, 173, 3); assert(renderer.barY == -1 && renderer.labels.size() == 4);
  paint(50, 150, 174, 3); assert(renderer.labels.back() == "50%" && renderer.fillWidth == 74);
  assert(renderer.barY >= 18 && renderer.barY + 4 <= 176);
}
'''
with tempfile.TemporaryDirectory(prefix="lyra-progress-") as temp:
    cpp = Path(temp) / "draw.cpp"
    exe = Path(temp) / "draw"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "src/components/themes/lyra"), str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("Lyra progress drawing and absence checks passed")
