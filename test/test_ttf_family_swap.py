#!/usr/bin/env python3
"""Exercise the renderer's real TTF family registration transaction."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "lib/GfxRenderer/GfxRenderer.cpp").read_text()
start = source.index("bool GfxRenderer::replaceTtfFonts(")
end = source.index("\n}\n", start) + len("\n}")
implementation = source[start:end]
program = r'''
#include <cassert>
#include <cstddef>
#include <map>
#define CROSSPOINT_VECTOR_FONTS 1
struct Family { int generation = 0; };
struct TtfEpdFont { int generation; Family family() const { return {generation}; } };
class GfxRenderer {
 public:
  struct TtfFontReplacement { int fontId; TtfEpdFont* expected; TtfEpdFont* replacement; };
  std::map<int, Family> fontMap;
  std::map<int, TtfEpdFont*> ttfFonts_;
  bool replaceTtfFonts(const TtfFontReplacement*, size_t);
};
''' + implementation + r'''
int main() {
  GfxRenderer renderer;
  TtfEpdFont oldMaster{1}, oldVariant{1}, newMaster{2}, newVariant{2}, other{9};
  renderer.fontMap.emplace(10, Family{1}); renderer.ttfFonts_[10] = &oldMaster;
  renderer.fontMap.emplace(11, Family{1}); renderer.ttfFonts_[11] = &oldVariant;
  GfxRenderer::TtfFontReplacement entries[] = {{10, &oldMaster, &newMaster}, {11, &other, &newVariant}};
  assert(!renderer.replaceTtfFonts(entries, 2));
  assert(renderer.ttfFonts_[10] == &oldMaster && renderer.fontMap.at(10).generation == 1);
  assert(renderer.ttfFonts_[11] == &oldVariant && renderer.fontMap.at(11).generation == 1);
  entries[1].expected = &oldVariant;
  entries[1].fontId = 10;
  assert(!renderer.replaceTtfFonts(entries, 2));
  assert(renderer.ttfFonts_[10] == &oldMaster);
  entries[1].fontId = 11;
  assert(renderer.replaceTtfFonts(entries, 2));
  assert(renderer.ttfFonts_[10] == &newMaster && renderer.fontMap.at(10).generation == 2);
  assert(renderer.ttfFonts_[11] == &newVariant && renderer.fontMap.at(11).generation == 2);
}
'''
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "ttf_swap.cpp"
    executable = Path(directory) / "ttf_swap"
    cpp.write_text(program)
    subprocess.run(["c++", "-std=c++20", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("TTF family registrations swap together or stay unchanged")
