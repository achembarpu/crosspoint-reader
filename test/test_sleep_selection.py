#!/usr/bin/env python3
"""Exercise production sleep-image selection with a counted fake card."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "src/activities/boot_sleep/SleepActivity.cpp").read_text()
selection = "HalFile findNextSleepCandidate(" + source.split("HalFile findNextSleepCandidate(", 1)[1].split(
    "\nbool drawSleepPopupPreservingFrame(", 1)[0]
harness = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>
#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)
template <class T> auto makeUniqueNoThrow(size_t n) {
  using Elem = std::remove_extent_t<T>;
  return std::unique_ptr<T>(new (std::nothrow) Elem[n]());
}
constexpr size_t MAX_SLEEP_FILE_NAME_LEN = 128;
enum class SleepRecentKind { Standard, Overlay };
struct Entry { std::string name; bool valid; };
std::vector<Entry> files[2];
int validations = 0;
struct HalFile {
  bool open = false, directory = false;
  int root = 0;
  size_t cursor = 0;
  Entry entry;
  explicit operator bool() const { return open; }
  bool isDirectory() const { return directory; }
  void close() { open = false; }
  HalFile openNextFile() {
    if (!directory || cursor >= files[root].size()) return {};
    return {true, false, 0, 0, files[root][cursor++]};
  }
  void getName(char* name, size_t size) const {
    std::strncpy(name, entry.name.c_str(), size - 1);
    name[size - 1] = '\0';
  }
};
struct StorageType {
  HalFile open(const char* path) {
    return {true, true, std::strcmp(path, "/a") == 0 ? 0 : 1, 0, {}};
  }
} Storage;
namespace FsHelpers {
  bool hasBmpExtension(std::string_view s) { return s.size() >= 4 && s.substr(s.size() - 4) == ".bmp"; }
  bool hasPngExtension(std::string_view s) { return s.size() >= 4 && s.substr(s.size() - 4) == ".png"; }
}
enum class BmpReaderError { Ok, Bad };
struct Bitmap {
  HalFile& file;
  explicit Bitmap(HalFile& f) : file(f) {}
  BmpReaderError parseHeaders() { ++validations; return file.entry.valid ? BmpReaderError::Ok : BmpReaderError::Bad; }
};
bool isValidPngHeader(HalFile& f) { ++validations; return f.entry.valid; }
struct CrossPointState { static constexpr size_t SLEEP_AVOID_REPEAT_LOOKBACK = 8; };
struct AppState { bool saveToFile() { return true; } } APP_STATE;
uint32_t seed = 0, state = 0;
uint16_t left = 0, total = 0;
void getLCGState(SleepRecentKind, uint32_t& a, uint32_t& b, uint16_t& c, uint16_t& d) {
  a = seed; b = state; c = left; d = total;
}
void setLCGState(SleepRecentKind, uint32_t a, uint32_t b, uint16_t c, uint16_t d) {
  seed = a; state = b; left = c; total = d;
}
long random(long) { return 0; }
''' + selection + r'''
int main() {
  for (int i = 0; i < 20; ++i) files[0].push_back({std::to_string(i) + ".bmp", true});
  std::vector<std::string> picked;
  for (int i = 0; i < 20; ++i) {
    std::string result;
    validations = 0;
    assert(selectRandomSleepFile("/a", "/b", SleepRecentKind::Standard, result));
    assert(validations == 1);  // Ordinary valid collections validate only the chosen file.
    assert(std::find(picked.begin(), picked.end(), result) == picked.end());
    picked.push_back(result);
  }
  seed = state = left = total = 0;
  files[0] = {{"broken.bmp", false}, {"valid.bmp", true}, {"ignored.txt", true}};
  files[1] = {{"also-broken.bmp", false}};
  for (int i = 0; i < 4; ++i) {
    std::string result;
    assert(selectRandomSleepFile("/a", "/b", SleepRecentKind::Standard, result));
    assert(result == "/a/valid.bmp");
  }
  seed = state = left = total = 0;
  files[0] = {{"broken.bmp", false}};
  files[1].clear();
  std::string result = "stale";
  assert(!selectRandomSleepFile("/a", "/b", SleepRecentKind::Standard, result));
  assert(result.empty());
  seed = state = left = total = 0;
  files[0] = {{"invalid.png", false}, {"valid.png", true}};
  assert(selectRandomSleepFile("/a", "/b", SleepRecentKind::Overlay, result));
  assert(result == "/a/valid.png");
}
'''
with tempfile.TemporaryDirectory(prefix="sleep-selection-") as temp:
    cpp, exe = Path(temp) / "test.cpp", Path(temp) / "test"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
