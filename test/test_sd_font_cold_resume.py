#!/usr/bin/env python3
"""Run actual cpfont/provider code across a cold restart with synthetic files."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
system_source = (root / "src/SdCardFontSystem.cpp").read_text()
renderer_source = (root / "lib/GfxRenderer/GfxRenderer.cpp").read_text()


def implementation(source, signature):
    start = source.index(signature)
    end = source.index("\n}\n", start) + len("\n}")
    return source[start:end]


methods = [
    implementation(system_source, "int SdCardFontSystem::variantFontId("),
    implementation(system_source, "bool SdCardFontSystem::loadVariant("),
    implementation(system_source, "bool SdCardFontSystem::loadCpfontVariant("),
    implementation(system_source, "shapedFontManifest::ResolveResult SdCardFontSystem::prepareShapedFace("),
    implementation(renderer_source, "shapedFontManifest::ResolveResult GfxRenderer::prepareShapedFace("),
]
program = r'''
#include <GfxRenderer.h>
#include <Logging.h>
#include <HalStorage.h>
#include <SdCardFont.h>
#include <SdCardFontManager.h>
#include <SdCardFontRegistry.h>
#include <ShapedFontManifest.h>
#include <VectorFontSupport.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <memory>
#include <vector>
class SdCardFontSystem {
 public:
  struct CpfontVariant { int fontId; uint32_t lastUse; };
  static constexpr size_t MAX_CPFONT_VARIANTS = 5;
  GfxRenderer* renderer_;
  SdCardFontRegistry registry_;
  SdCardFontManager manager_;
  std::atomic<bool> registryDirty_{false};
  std::vector<CpfontVariant> cpfontVariants_;
  uint32_t variantClock_ = 0;
  uint16_t pinnedShapedLayouts_ = 0;
  explicit SdCardFontSystem(GfxRenderer& renderer) : renderer_(&renderer) {
    registry_.family.files.emplace_back();
    registry_.family.files.back().pointSize = 8;
    registry_.family.files.emplace_back();
    registry_.family.files.back().pointSize = 12;
    FontVariantProvider provider;
    provider.ctx = this;
    provider.load = [](void* ctx, int id) { return static_cast<SdCardFontSystem*>(ctx)->loadVariant(id); };
    provider.prepareShaped = [](void* ctx, int id, uint8_t style, shapedFontIdentity::Digest& digest) {
      return static_cast<SdCardFontSystem*>(ctx)->prepareShapedFace(id, style, digest);
    };
    renderer.setFontVariantProvider(provider);
  }
  static int variantFontId(int, uint8_t);
  bool loadVariant(int);
  bool loadCpfontVariant(const SdCardFontFamilyInfo&, uint8_t, int);
  shapedFontManifest::ResolveResult prepareShapedFace(int, uint8_t, shapedFontIdentity::Digest&);
};
''' + "\n".join(methods) + r'''
void put16(std::vector<uint8_t>& bytes, size_t offset, uint16_t value) {
  bytes[offset] = value; bytes[offset + 1] = value >> 8;
}
void put32(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
  put16(bytes, offset, value); put16(bytes, offset + 2, value >> 16);
}
std::vector<uint8_t> font(unsigned size) {
  const size_t glyphOffset = 64 + 24;
  const size_t bitmapOffset = glyphOffset + 3 * sizeof(EpdGlyph);
  std::vector<uint8_t> bytes(bitmapOffset + 24, 0);
  memcpy(bytes.data(), "CPFONT\0\0", 8); put16(bytes, 8, CPFONT_VERSION); bytes[12] = 1;
  put32(bytes, 36, 2); put32(bytes, 40, 3); bytes[44] = size; put16(bytes, 45, size);
  put32(bytes, 56, 64); put32(bytes, 64, 0x0995); put32(bytes, 68, 0x0996);
  put32(bytes, 76, 0xfffd); put32(bytes, 80, 0xfffd); put32(bytes, 84, 2);
  for (size_t i = 0; i < 3; ++i) {
    EpdGlyph glyph{}; glyph.width = 8; glyph.height = 8; glyph.advanceX = size << 4;
    glyph.dataLength = 8; glyph.dataOffset = i * 8;
    memcpy(bytes.data() + glyphOffset + i * sizeof(glyph), &glyph, sizeof(glyph));
  }
  return bytes;
}
shapedFontManifest::ResolveResult resolve(void* ctx, int32_t id, uint8_t style, shapedFontIdentity::Digest& digest) {
  return static_cast<GfxRenderer*>(ctx)->prepareShapedFace(id, style, digest);
}
bool read(void* ctx, uint64_t offset, uint8_t* output, size_t count) {
  auto& bytes = *static_cast<std::vector<uint8_t>*>(ctx);
  if (offset > bytes.size() || count > bytes.size() - offset) return false;
  memcpy(output, bytes.data() + offset, count); return true;
}
bool write(void* ctx, const uint8_t* bytes, size_t count) {
  auto& output = *static_cast<std::vector<uint8_t>*>(ctx);
  output.insert(output.end(), bytes, bytes + count); return true;
}
int main() {
  using R = shapedFontManifest::Result;
  sdFontTestFiles["fixture8"] = font(8);
  sdFontTestFiles["fixture12"] = font(12);
  std::vector<uint8_t> manifest;
  int rootId = 0, fallbackId = 0;
  {
    GfxRenderer renderer;
    SdCardFontSystem system(renderer);
    assert(system.manager_.loadFamily(system.registry_.family, renderer, 8));
    rootId = system.manager_.getFontId("Fixture");
    fallbackId = system.variantFontId(rootId, 12);
    shapedFontManifest::Collector collector;
    for (uint8_t style = 0; style < 4; ++style) {
      assert(collector.record(rootId, style, resolve, &renderer));
      assert(collector.record(fallbackId, style, resolve, &renderer));
    }
    assert(shapedFontManifest::write(collector, write, &manifest));
  }
  auto validateAfterRestart = [&]() {
    GfxRenderer renderer;
    SdCardFontSystem system(renderer);
    assert(system.manager_.loadFamily(system.registry_.family, renderer, 8));
    assert(system.manager_.getFontId("Fixture") == rootId);
    assert(renderer.getSdCardFonts().count(fallbackId) == 0);
    return shapedFontManifest::validate(read, &manifest, 0, manifest.size(), resolve, &renderer);
  };
  assert(validateAfterRestart() == R::Valid);
  sdFontTestFiles["fixture12"].back() ^= 1; // Same-size fallback replacement.
  assert(validateAfterRestart() == R::Changed);
  sdFontTestFiles.erase("fixture12");
  assert(validateAfterRestart() == R::Unavailable);
  {
    GfxRenderer renderer;
    SdCardFontSystem system(renderer);
    assert(system.manager_.loadFamily(system.registry_.family, renderer, 8));
    for (int id = 100; id < 105; ++id) system.cpfontVariants_.push_back({id, 0});
    system.pinnedShapedLayouts_ = 1;
    assert(!system.loadCpfontVariant(system.registry_.family, 12, 300));
    assert(system.cpfontVariants_.size() == 5 && system.cpfontVariants_[0].fontId == 100);
  }
}
'''
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "cold_cpfont.cpp"
    executable = Path(directory) / "cold_cpfont"
    cpp.write_text(program)
    include_dirs = [root / "test/sd_card_font/stubs", root / "lib/EpdFont", root / "lib/GfxRenderer",
                    root / "lib/OtShaper", root / "lib/Utf8", root / "lib/Memory"]
    sources = [root / "lib/EpdFont/SdCardFont.cpp", root / "lib/EpdFont/SdCardFontManager.cpp",
               root / "lib/EpdFont/EpdFont.cpp", root / "lib/EpdFont/ComplexShaper.cpp",
               root / "lib/EpdFont/ShapedFontIdentity.cpp", root / "lib/EpdFont/ShapedFontManifest.cpp",
               root / "lib/Utf8/Utf8.cpp", *sorted((root / "lib/OtShaper").glob("*.cpp"))]
    command = ["c++", "-std=c++20", "-O1", "-DSIMULATOR=1", "-Wno-deprecated-declarations"]
    for path in include_dirs:
        command.extend(["-I", str(path)])
    command.extend([str(cpp), *(str(path) for path in sources), "-o", str(executable)])
    subprocess.run(command, check=True)
    subprocess.run([str(executable)], check=True)
print("Real cpfont provider restores a cold fallback and detects changed or missing files")
