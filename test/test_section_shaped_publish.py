"""Verify v80 shaped-manifest publication and its failure boundaries."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
program = r'''
#include <SectionShapedManifest.h>
#include <cassert>
#include <cstring>
#include <vector>
struct File {
  std::vector<uint8_t> data = std::vector<uint8_t>(70, 0);
  size_t pos = 70, writes = 0, failAt = SIZE_MAX;
  size_t position() const { return pos; }
  bool seek(size_t target) { if (target > data.size()) return false; pos = target; return true; }
  size_t write(const uint8_t* bytes, size_t count) {
    if (writes++ == failAt) return 0;
    if (pos + count > data.size()) data.resize(pos + count);
    memcpy(data.data() + pos, bytes, count); pos += count; return count;
  }
};
struct Source { uint8_t byte = 3; unsigned resolves = 0, changeAt = 0; };
shapedFontManifest::ResolveResult resolve(void* ctx, int32_t, uint8_t, shapedFontIdentity::Digest& out) {
  auto& source = *static_cast<Source*>(ctx);
  if (++source.resolves == source.changeAt) ++source.byte;
  out.fill(source.byte); return shapedFontManifest::ResolveResult::Available;
}
int main() {
  static_assert(sectionCache::HEADER_SIZE == 70 && sectionCache::SHAPED_IDENTITY_OFFSET == 39);
  Source source; shapedFontManifest::Collector entries;
  assert(entries.record(41, 0, resolve, &source));
  File file;
  assert(sectionCache::writeShapedManifest(file, entries, resolve, &source));
  uint32_t offset = 0, length = 0;
  memcpy(&offset, file.data.data() + 40, 4); memcpy(&length, file.data.data() + 44, 4);
  assert(file.data[39] == 1 && offset == 70 && length == shapedFontManifest::HEADER_BYTES + shapedFontManifest::ENTRY_BYTES);
  assert(file.pos == file.data.size() && file.data[offset] == shapedFontManifest::VERSION);
  File failedWrite; failedWrite.failAt = 1;
  assert(!sectionCache::writeShapedManifest(failedWrite, entries, resolve, &source));
  assert(failedWrite.data[39] == 0);
  File changed; source.changeAt = source.resolves + 2;
  assert(!sectionCache::writeShapedManifest(changed, entries, resolve, &source));
  assert(changed.data[39] == 0);
  shapedFontManifest::Collector empty;
  File english;
  assert(sectionCache::writeShapedManifest(english, empty, resolve, &source));
  assert(english.data.size() == 70 && english.writes == 0);
}
'''
with tempfile.TemporaryDirectory(prefix="section-shaped-publish-") as directory:
    cpp = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    cpp.write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-I", str(root / "lib/EpdFont"), "-I",
                    str(root / "lib/Epub/Epub"), str(cpp), str(root / "lib/EpdFont/ShapedFontManifest.cpp"),
                    "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("Shaped manifest publication patches v80 only after successful identity checks")
