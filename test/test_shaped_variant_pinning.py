"""Exercise actual TTF variant eviction with and without a shaped-layout pin."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "src/SdCardFontSystem.cpp").read_text()
start = source.index("bool SdCardFontSystem::loadTtfVariant(")
end = source.index("\n}\n", start) + len("\n}")
method = source[start:end]
harness = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <vector>
#define LOG_ERR(...)
template <class T> std::unique_ptr<T> makeUniqueNoThrow() { return std::make_unique<T>(); }
struct TtfEpdFont {
  bool loadVariantOf(TtfEpdFont&, uint8_t, bool, int, int) { return true; }
  void build(const char*) {}
  int family() const { return 1; }
};
struct Renderer {
  int evicted = 0;
  void unregisterTtfFont(int) { ++evicted; }
  void removeFont(int) {}
  void insertFont(int, int) {}
  void registerTtfFont(int, TtfEpdFont*) {}
};
struct SdCardFontSystem {
  struct Variant { int fontId; uint32_t lastUse; std::unique_ptr<TtfEpdFont> font; };
  static constexpr size_t MAX_TTF_VARIANTS = 2;
  std::unique_ptr<TtfEpdFont> ttf_ = std::make_unique<TtfEpdFont>();
  std::vector<Variant> ttfVariants_;
  uint16_t pinnedShapedLayouts_ = 0;
  uint32_t variantClock_ = 3;
  Renderer* renderer_;
  bool loadTtfVariant(uint8_t, int);
};
''' + method + r'''
int main() {
  Renderer renderer;
  SdCardFontSystem fonts;
  fonts.renderer_ = &renderer;
  fonts.ttfVariants_.push_back({10, 1, std::make_unique<TtfEpdFont>()});
  fonts.ttfVariants_.push_back({20, 2, std::make_unique<TtfEpdFont>()});
  fonts.pinnedShapedLayouts_ = 1;
  assert(!fonts.loadTtfVariant(16, 30));
  assert(renderer.evicted == 0 && fonts.ttfVariants_.size() == 2 && fonts.ttfVariants_[0].fontId == 10);
  fonts.pinnedShapedLayouts_ = 0;
  assert(fonts.loadTtfVariant(16, 30));
  assert(renderer.evicted == 1 && fonts.ttfVariants_.size() == 2 && fonts.ttfVariants_[1].fontId == 30);
}
'''
with tempfile.TemporaryDirectory(prefix="shaped-variant-pin-") as directory:
    cpp = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("Pinned shaped layouts protect TTF variants from LRU eviction")
