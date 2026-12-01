#!/usr/bin/env python3
"""Exercise the real renderer's stored-face dispatch with a changed fallback."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "lib/GfxRenderer/GfxRenderer.cpp").read_text()


def implementation(signature):
    start = source.index(signature)
    end = source.index("\n}\n", start) + len("\n}")
    return source[start:end]


draw = implementation("void GfxRenderer::drawText(const int fontId, const int x, const int y, const LaidOutText&")
measure = implementation("int GfxRenderer::getTextAdvanceX(const int fontId, const LaidOutText&")
program = r'''
#include <cassert>
#include <map>
#include <string>
namespace BidiUtils { enum class BidiBaseDir { AUTO }; }
struct EpdFontFamily { enum Style { REGULAR }; };
struct VisualText { const char* text; bool shaped; };
class GfxRenderer {
 public:
  enum class TextMeasureMode { Layout };
  struct LaidOutText { const char* text; const char* display; };
  std::map<int, int> fontMap;
  mutable int fallbackCalls = 0;
  mutable int drawnFont = 0;
  int resolveTextFontId(int, const char*, EpdFontFamily::Style) const { ++fallbackCalls; return 77; }
  void drawVisualText(int, int resolved, int, int, const char*, bool, bool, EpdFontFamily::Style, int8_t) const {
    drawnFont = resolved;
  }
  int measureVisualText(int resolved, const char*, bool, EpdFontFamily::Style, int8_t, TextMeasureMode) const {
    return resolved;
  }
  void drawText(int, int, int, const LaidOutText&, bool, EpdFontFamily::Style, BidiUtils::BidiBaseDir, int8_t) const;
  int getTextAdvanceX(int, const LaidOutText&, EpdFontFamily::Style, int8_t, BidiUtils::BidiBaseDir,
                      TextMeasureMode) const;
};
VisualText resolveLaidOutText(const GfxRenderer::LaidOutText& text, std::string&, BidiUtils::BidiBaseDir,
                             const std::map<int, int>&, int, EpdFontFamily::Style) {
  return {text.display ? text.display : text.text, text.display != nullptr};
}
''' + draw + "\n" + measure + r'''
int main() {
  GfxRenderer renderer;
  GfxRenderer::LaidOutText stored{"logical", "stored"};
  renderer.drawText(42, 0, 0, stored, true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO, 0);
  assert(renderer.drawnFont == 42 && renderer.fallbackCalls == 0);
  assert(renderer.getTextAdvanceX(42, stored, EpdFontFamily::REGULAR, 0, BidiUtils::BidiBaseDir::AUTO,
                                  GfxRenderer::TextMeasureMode::Layout) == 42);
  assert(renderer.fallbackCalls == 0);
  GfxRenderer::LaidOutText ordinary{"logical", nullptr};
  renderer.drawText(42, 0, 0, ordinary, true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO, 0);
  assert(renderer.drawnFont == 77 && renderer.fallbackCalls == 1);
  assert(renderer.getTextAdvanceX(42, ordinary, EpdFontFamily::REGULAR, 0, BidiUtils::BidiBaseDir::AUTO,
                                  GfxRenderer::TextMeasureMode::Layout) == 77);
  assert(renderer.fallbackCalls == 2);
}
'''
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "binding.cpp"
    executable = Path(directory) / "binding"
    cpp.write_text(program)
    subprocess.run(["c++", "-std=c++20", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Stored display faces stay bound across fallback changes")
