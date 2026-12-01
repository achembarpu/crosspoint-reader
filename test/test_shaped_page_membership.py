"""Exercise the actual section page callback against omitted shaped faces."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "lib/Epub/Epub/Section.cpp").read_text()
start = source.index("bool Section::onPageComplete(")
end = source.index("\n}\n", start) + len("\n}")
method = source[start:end]
harness = r'''
#include <ShapedFontManifest.h>
#include <cassert>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>
#define LOG_ERR(...)
#define LOG_DBG(...)
struct File { explicit operator bool() const { return true; } uint32_t position() const { return 7; } };
struct Page {
  std::vector<std::pair<int, uint8_t>> faces;
  mutable int writes = 0;
  bool visitShapedFaces(int, bool (*visit)(void*, int, uint8_t), void* context) const {
    for (auto [id, style] : faces) if (!visit(context, id, style)) return false;
    return true;
  }
  bool serialize(File&) const { ++writes; return true; }
  bool containsImageSourcePosition(int) const { return false; }
};
struct Table { struct Entry { uint32_t pos; uint16_t p, li; uint32_t offset; };
  bool tryAppend(Entry) { return true; }
};
struct Section {
  struct BuildContext { shapedFontManifest::Collector shapedFaces; int sectionFontId = 0; Table lut; };
  File file; std::optional<int> imageTarget_, imageTargetPage_;
  uint16_t builtPageCount_ = 0, pageCount = 0;
  bool onPageComplete(BuildContext&, const Page&, uint16_t, uint16_t, uint32_t);
};
''' + method + r'''
shapedFontManifest::ResolveResult resolve(void*, int32_t, uint8_t, shapedFontIdentity::Digest& out) {
  out.fill(3); return shapedFontManifest::ResolveResult::Available;
}
int main() {
  Section section; Section::BuildContext build; Page page;
  assert(build.shapedFaces.record(10, 0, resolve, nullptr));
  page.faces = {{10, 0}, {20, 1}};
  assert(!section.onPageComplete(build, page, 0, 0, 0));
  assert(page.writes == 0 && section.builtPageCount_ == 0);
  assert(build.shapedFaces.record(20, 1, resolve, nullptr));
  assert(section.onPageComplete(build, page, 0, 0, 0));
  assert(page.writes == 1 && section.builtPageCount_ == 1);
  page.faces[1].second = 0; // Same family, wrong style must not authorize its glyph IDs.
  assert(!section.onPageComplete(build, page, 0, 0, 0));
  assert(page.writes == 1 && section.builtPageCount_ == 1);
}
'''
with tempfile.TemporaryDirectory(prefix="shaped-page-membership-") as directory:
    cpp = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-I", str(root / "lib/EpdFont"), str(cpp),
                    str(root / "lib/EpdFont/ShapedFontManifest.cpp"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("Section page writer rejects missing or wrong-style shaped face identities")
