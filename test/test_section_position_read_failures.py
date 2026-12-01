"""Inject cache failures into Section's real position lookup methods."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "lib/Epub/Epub/Section.cpp").read_text()

def method(signature):
    start = source.index(signature)
    end = source.index("\n}\n", start) + len("\n}")
    return source[start:end]

methods = method("std::optional<uint16_t> Section::getParagraphIndexForPage(") + "\n" + method(
    "std::optional<uint32_t> Section::getVisibleTextOffsetForPage(")
harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>
#define LOG_ERR(...)
constexpr uint32_t HEADER_SIZE = 70;
constexpr uint8_t SECTION_FILE_VERSION = 80, SECTION_FILE_PARTIAL_VERSION = 202;
bool available = true, readFails = false, seekFails = false, identityValid = true, offsetValid = true;
std::vector<uint8_t> bytes(90);
struct HalFile {
  size_t position = 0;
  size_t size() const { return bytes.size(); }
  bool seek(size_t p) { position = p; return !seekFails && p <= bytes.size(); }
  int read(void* output, size_t count) {
    if (readFails || position + count > bytes.size()) return 0;
    memcpy(output, bytes.data() + position, count); position += count; return count;
  }
};
struct StorageType { bool openFileForRead(const char*, const char*, HalFile&) { return available; } } Storage;
namespace serialization {
template <class T> bool tryReadPod(HalFile& f, T& out) { return f.read(&out, sizeof(out)) == sizeof(out); }
}
namespace sectionCache {
template <class... Args> bool readVisibleTextOffset(HalFile&, uint16_t, uint8_t, uint8_t, uint32_t& out, Args...) {
  out = 17; return offsetValid;
}
}
void validateManifestForSelection() {}
struct Section {
  struct Item { uint32_t visibleTextOffset = 0; };
  struct Build { std::vector<Item> lut; };
  Build* build_ = nullptr;
  bool hasPublishedCache_ = true, partial_ = false;
  const char* filePath = "fixture";
  int renderer = 0;
  bool validateShapedLookup(HalFile&) const { return identityValid; }
  std::optional<uint16_t> getParagraphIndexForPage(uint16_t, bool*) const;
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t, bool*) const;
};
''' + methods + r'''
int main() {
  uint32_t lut = 74; uint16_t count = 2, indexes[] = {7, 9};
  memcpy(bytes.data() + HEADER_SIZE - 12, &lut, 4);
  memcpy(bytes.data() + lut, &count, 2);
  memcpy(bytes.data() + lut + 2, indexes, sizeof(indexes));
  Section section; bool failed = true;
  assert(section.getParagraphIndexForPage(1, &failed) == 9 && !failed);
  assert(!section.getParagraphIndexForPage(2, &failed) && !failed);
  readFails = true; assert(!section.getParagraphIndexForPage(0, &failed) && failed); readFails = false;
  seekFails = true; assert(!section.getParagraphIndexForPage(0, &failed) && failed); seekFails = false;
  identityValid = false; assert(!section.getParagraphIndexForPage(0, &failed) && failed); identityValid = true;
  available = false; assert(!section.getParagraphIndexForPage(0, &failed) && failed);
  assert(!section.getVisibleTextOffsetForPage(0, &failed) && failed); available = true;
  assert(section.getVisibleTextOffsetForPage(0, &failed) == 17 && !failed);
  offsetValid = false; assert(!section.getVisibleTextOffsetForPage(0, &failed) && failed);
  Section::Build build; build.lut.push_back({42}); section.build_ = &build;
  assert(section.getVisibleTextOffsetForPage(0, &failed) == 42 && !failed);
}
'''
with tempfile.TemporaryDirectory(prefix="section-position-failure-") as directory:
    cpp = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("Section position lookups report file, seek, read and face validation failures")
