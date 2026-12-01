#!/usr/bin/env python3
"""Exercise the actual provider dispatch through a cold in-memory restart."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
renderer_source = (root / "lib/GfxRenderer/GfxRenderer.cpp").read_text()
system_source = (root / "src/SdCardFontSystem.cpp").read_text()


def implementation(source, signature):
    start = source.index(signature)
    end = source.index("\n}\n", start) + len("\n}")
    return source[start:end]


renderer = implementation(renderer_source, "shapedFontManifest::ResolveResult GfxRenderer::prepareShapedFace(")
system = implementation(system_source, "shapedFontManifest::ResolveResult SdCardFontSystem::prepareShapedFace(")
program = r'''
#include <ShapedFontManifest.h>
#include <FontVariantProvider.h>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>
#define CROSSPOINT_VECTOR_FONTS 1
struct HalStorage { struct ExclusiveStorage {}; };
struct TtfEpdFont {};
class GfxRenderer {
 public:
  FontVariantProvider fontVariantProvider_;
  std::map<int, int> fontMap;
  std::map<int, TtfEpdFont*> ttfFonts;
  bool ensureFontLoaded(int id) const {
    if (fontMap.count(id)) return true;
    return fontVariantProvider_.load && fontVariantProvider_.load(fontVariantProvider_.ctx, id) && fontMap.count(id);
  }
  const std::map<int, TtfEpdFont*>& getTtfFonts() const { return ttfFonts; }
  shapedFontManifest::ResolveResult prepareShapedFace(int, uint8_t, shapedFontIdentity::Digest&) const;
};
struct SdCardFontManager {
  enum class ShapeRefresh { Ready, Changed, Unavailable };
  int changed = 0;
  ShapeRefresh refreshForShaping(int id, GfxRenderer&, shapedFontIdentity::Digest& digest) {
    if (id == changed) return ShapeRefresh::Changed;
    if (id != 101 && id != 102) return ShapeRefresh::Unavailable;
    digest.fill(static_cast<uint8_t>(id));
    return ShapeRefresh::Ready;
  }
};
class SdCardFontSystem {
 public:
  struct Variant { int fontId; std::unique_ptr<TtfEpdFont> font; };
  GfxRenderer* renderer_ = nullptr;
  std::atomic<bool> registryDirty_{false};
  SdCardFontManager manager_;
  std::unique_ptr<TtfEpdFont> ttf_;
  int ttfFontId_ = 201;
  std::vector<std::unique_ptr<TtfEpdFont>> ttfUi_;
  std::vector<int> ttfUiIds_;
  std::vector<Variant> ttfVariants_;
  int missing = 0;
  bool load(int id) {
    if (id == missing || (id != 101 && id != 102)) return false;
    renderer_->fontMap[id] = 1;
    return true;
  }
  bool refreshTtfForShaping(uint8_t style, shapedFontIdentity::Digest& regular,
                            shapedFontIdentity::Digest& selected) {
    regular.fill(1); selected.fill(static_cast<uint8_t>(style + 1)); return true;
  }
  shapedFontManifest::ResolveResult prepareShapedFace(int, uint8_t, shapedFontIdentity::Digest&);
};
''' + renderer + "\n" + system + r'''
int main() {
  using R = shapedFontManifest::ResolveResult;
  GfxRenderer renderer;
  SdCardFontSystem system;
  system.renderer_ = &renderer;
  renderer.fontVariantProvider_.ctx = &system;
  renderer.fontVariantProvider_.load = [](void* p, int id) { return static_cast<SdCardFontSystem*>(p)->load(id); };
  renderer.fontVariantProvider_.prepareShaped = [](void* p, int id, uint8_t style, shapedFontIdentity::Digest& out) {
    return static_cast<SdCardFontSystem*>(p)->prepareShapedFace(id, style, out);
  };
  shapedFontIdentity::Digest out{};
  // Empty maps model a restart: both primary and fallback must be loaded lazily.
  for (int id : {101, 102}) for (uint8_t style = 0; style < 4; ++style) {
    assert(renderer.prepareShapedFace(id, style, out) == R::Available);
    assert(out[0] == id);
  }
  renderer.fontMap.clear(); system.missing = 102;
  assert(renderer.prepareShapedFace(102, 0, out) == R::Unavailable);
  system.missing = 0; system.manager_.changed = 102;
  assert(renderer.prepareShapedFace(102, 0, out) == R::Changed);
  system.registryDirty_.store(true);
  assert(renderer.prepareShapedFace(101, 0, out) == R::Unavailable);
  system.registryDirty_.store(false);
  // Publisher-owned registrations have no validated cold resolver.
  TtfEpdFont publisher;
  renderer.fontMap[999] = 1; renderer.ttfFonts[999] = &publisher;
  assert(renderer.prepareShapedFace(999, 0, out) == R::Unavailable);
  system.ttf_ = std::make_unique<TtfEpdFont>();
  renderer.fontMap[201] = 1; renderer.ttfFonts[201] = system.ttf_.get();
  for (uint8_t style = 0; style < 4; ++style) {
    assert(renderer.prepareShapedFace(201, style, out) == R::Available);
    assert(out[0] == style + 1);
  }
}
'''
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "cold_provider.cpp"
    executable = Path(directory) / "cold_provider"
    cpp.write_text(program)
    subprocess.run(["c++", "-std=c++20", "-I", str(root / "lib/EpdFont"), "-I", str(root / "lib/GfxRenderer"),
                    str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Cold provider resolves primary and fallback, and preserves unavailable/changed results")
