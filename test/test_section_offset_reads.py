"""Verify section position lookups with short reads and failed seeks."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "lib/Epub/Epub/Section.cpp").read_text()
constants = source[source.index("constexpr uint8_t SECTION_FILE_VERSION"):source.index("}  // namespace")]
methods = source[source.index("std::optional<uint32_t> Section::getVisibleTextOffsetForPage("):]
harness = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#define LOG_ERR(...) ((void)0)

struct HalFile {
  static inline std::vector<uint8_t> bytes;
  static inline int readFault = -1, seekFault = -1, reads, seeks;
  size_t position = 0;

  size_t size() const { return bytes.size(); }
  bool seek(size_t offset) {
    if (seeks++ == seekFault || offset > bytes.size()) return false;
    position = offset;
    return true;
  }
  int read(void* out, size_t count) {
    if (reads++ == readFault) return 0;
    const size_t available = std::min(count, bytes.size() - position);
    if (available > 0) std::memcpy(out, bytes.data() + position, available);
    position += available;
    return static_cast<int>(available);
  }
};

struct {
  bool openFileForRead(const char*, const std::string&, HalFile&) const { return true; }
} Storage;

namespace serialization {
template <class T>
bool tryReadPod(HalFile& file, T& result) {
  return file.read(&result, sizeof(result)) == static_cast<int>(sizeof(result));
}
}

struct Section {
  struct Entry { uint32_t visibleTextOffset; };
  struct Build { std::vector<Entry> lut; };
  std::unique_ptr<Build> build_;
  std::string filePath;
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t page) const;
  std::optional<uint16_t> getPageForVisibleTextOffset(uint32_t offset, bool preferFirstAtOffset = false) const;
};
''' + constants + methods + r'''

int main() {
  constexpr uint16_t pageCount = 65;
  constexpr uint32_t tableOffset = HEADER_SIZE + 24;
  uint32_t offsets[pageCount];
  for (uint16_t page = 0; page < pageCount; ++page) offsets[page] = page * 1000;
  offsets[32] = offsets[31];  // Image-only page at a batch boundary.

  auto& bytes = HalFile::bytes;
  bytes.resize(tableOffset + sizeof(offsets));
  bytes[0] = SECTION_FILE_VERSION;
  std::memcpy(bytes.data() + HEADER_SIZE - 5 * sizeof(uint32_t) - sizeof(pageCount), &pageCount, sizeof(pageCount));
  std::memcpy(bytes.data() + HEADER_SIZE - sizeof(tableOffset), &tableOffset, sizeof(tableOffset));
  std::memcpy(bytes.data() + tableOffset, offsets, sizeof(offsets));

  Section section;
  assert(section.getVisibleTextOffsetForPage(64) == 64000);
  assert(HalFile::reads == 2 && HalFile::seeks == 1);
  assert(section.getPageForVisibleTextOffset(31000, true) == 31);
  assert(section.getPageForVisibleTextOffset(31000) == 32);
  assert(!section.getVisibleTextOffsetForPage(65));
  assert(section.getPageForVisibleTextOffset(90000) == 64);
  bytes[0] = SECTION_FILE_PARTIAL_VERSION;
  assert(!section.getPageForVisibleTextOffset(90000));

  // Never return a plausible-looking reading position when the header or an
  // offset batch is unavailable, including the final page's direct read.
  for (int readFault : {0, 1}) {
    HalFile::reads = HalFile::seeks = 0;
    HalFile::readFault = readFault;
    assert(!section.getVisibleTextOffsetForPage(64));
  }
  for (int readFault : {0, 1, 2, 3}) {
    HalFile::reads = HalFile::seeks = 0;
    HalFile::readFault = readFault;
    assert(!section.getPageForVisibleTextOffset(64000));
  }
  HalFile::readFault = -1;
  HalFile::seekFault = 0;
  HalFile::seeks = 0;
  assert(!section.getVisibleTextOffsetForPage(64));
  HalFile::seeks = 0;
  assert(!section.getPageForVisibleTextOffset(64000));
  HalFile::seekFault = -1;

  bytes[0] = SECTION_FILE_INCOMPLETE_VERSION;
  assert(!section.getVisibleTextOffsetForPage(64));
  assert(!section.getPageForVisibleTextOffset(64000));

  bytes[0] = SECTION_FILE_VERSION;
  uint32_t badOffset = UINT32_MAX - 2;
  std::memcpy(bytes.data() + HEADER_SIZE - sizeof(badOffset), &badOffset, sizeof(badOffset));
  assert(!section.getVisibleTextOffsetForPage(64));
  assert(!section.getPageForVisibleTextOffset(64000));

  section.build_ = std::make_unique<Section::Build>();
  section.build_->lut = {{0}, {300}};
  assert(section.getVisibleTextOffsetForPage(1) == 300);
  assert(section.getPageForVisibleTextOffset(300) == 1);
}
'''

with tempfile.TemporaryDirectory() as work:
    cpp = Path(work) / "test.cpp"
    cpp.write_text(harness)
    binary = Path(work) / "test"
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
