"""Exercise production preflight dispatch with replaced and missing fallback faces."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "lib/GfxRenderer/GfxRenderer.cpp").read_text()
start = source.index("bool GfxRenderer::prepareComplexLayout(")
end = source.index("\n}\n", start) + len("\n}")
method = source[start:end]
harness = r'''
#include <ShapedFontManifest.h>
#include <cassert>
#include <map>
struct EpdFontFamily { enum Style { REGULAR = 0, BOLD = 1 }; };
class GfxRenderer {
 public:
  mutable shapedFontManifest::Collector* shapedSectionCollector_ = nullptr;
  struct Provider { bool (*pinShapedLayout)(void*); void (*unpinShapedLayout)(void*); } fontVariantProvider_{
    [](void*) { return true; }, [](void*) {}};
  mutable std::map<int, int> sdCardFonts_, ttfFonts_;
  std::map<int, int> fallbackFontMap_;
  mutable std::map<int, int> source = {{10, 1}, {20, 2}};
  mutable int preparations = 0;
  bool ensureFontLoaded(int id) const {
    if (!source.count(id)) return false;
    sdCardFonts_[id] = 1; return true;
  }
  shapedFontManifest::ResolveResult prepareShapedFace(int id, uint8_t style, shapedFontIdentity::Digest& out) const {
    ++preparations;
    if (!source.count(id)) return shapedFontManifest::ResolveResult::Unavailable;
    out.fill(source.at(id) + style); return shapedFontManifest::ResolveResult::Available;
  }
  bool prepareComplexLayout(int, EpdFontFamily::Style) const;
};
''' + method + r'''
int main() {
  GfxRenderer renderer;
  renderer.fallbackFontMap_[10] = 20;
  assert(renderer.prepareComplexLayout(10, EpdFontFamily::REGULAR));
  assert(renderer.preparations == 0); // No section build: no source scan.
  shapedFontManifest::Collector collector;
  renderer.shapedSectionCollector_ = &collector;
  assert(renderer.prepareComplexLayout(10, EpdFontFamily::REGULAR));
  assert(collector.contains(10, 0) && collector.contains(20, 0));
  renderer.sdCardFonts_.erase(20); // Evicted, then restored from the same source.
  assert(renderer.prepareComplexLayout(10, EpdFontFamily::REGULAR));
  renderer.sdCardFonts_.erase(20);
  renderer.source[20] = 9; // Same locator, changed source after eviction.
  assert(!renderer.prepareComplexLayout(10, EpdFontFamily::REGULAR));
  assert(collector.failed());
  shapedFontManifest::Collector missing;
  renderer.shapedSectionCollector_ = &missing;
  renderer.source.erase(20);
  assert(!renderer.prepareComplexLayout(10, EpdFontFamily::REGULAR));
}
'''
with tempfile.TemporaryDirectory(prefix="shaped-preflight-") as directory:
    cpp = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-I", str(root / "lib/EpdFont"), str(cpp),
                    str(root / "lib/EpdFont/ShapedFontManifest.cpp"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("Shaped preflight refreshes the primary and fallback before layout")
