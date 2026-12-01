"""Exercise the actual EPUB Home progress gate with protection and TXT fakes."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "lib/Epub/Epub.cpp").read_text()
method = "bool Epub::readCachedProgress(" + source.split("bool Epub::readCachedProgress(", 1)[1].split(
    "\n// Calculate progress in book", 1)[0]
harness = r'''
#include <algorithm>
#include <cassert>
#include <string>
bool protectionOk = true, snapshotOk = true, textFile = false, textOk = true, malformedText = false;
int protectionCalls = 0, snapshotCalls = 0, textCalls = 0;
unsigned checkedSize = 0;
struct BookMetadataCache {
  struct ProgressSnapshot { unsigned short spineCount = 0; unsigned previous = 0, current = 0, total = 0; };
  static bool readProgressSnapshot(const std::string&, int index, ProgressSnapshot& out) {
    ++snapshotCalls;
    if (!snapshotOk || index < 0 || index > 2) return false;
    if (textFile && !malformedText) {
      if (index > 1) return false;
      out = {1, 0, 100, 100};
    } else {
      out = index == 0 ? ProgressSnapshot{2, 0, 20, 100} : ProgressSnapshot{2, 20, 60, 100};
    }
    return true;
  }
};
struct Txt {
  enum class CacheStatus { Valid, Invalid, Unavailable };
  static bool isTxtOrMd(const std::string&) { return textFile; }
  static CacheStatus validateCache(const std::string&, const std::string&, unsigned size) {
    ++textCalls; checkedSize = size;
    return textOk ? CacheStatus::Valid : CacheStatus::Unavailable;
  }
};
struct Epub {
  std::string filepath = "book", cachePath = "cache";
  bool openProtection() { ++protectionCalls; return protectionOk; }
  bool readCachedProgress(int spineIndex, float chapterProgress, int& percent);
};
''' + method + r'''
int main() {
  Epub epub; int value = 77;
  protectionOk = false; assert(!epub.readCachedProgress(1, .5f, value));
  assert(value == 77 && snapshotCalls == 0 && textCalls == 0);
  protectionOk = true; snapshotOk = false;
  assert(!epub.readCachedProgress(1, .5f, value)); assert(value == 77 && textCalls == 0);
  snapshotOk = true; textFile = true; textOk = false;
  assert(!epub.readCachedProgress(0, .5f, value)); assert(value == 77 && checkedSize == 100);
  const int validations = textCalls;
  malformedText = true; textOk = true;
  assert(!epub.readCachedProgress(0, .5f, value)); assert(value == 77 && textCalls == validations);
  malformedText = false;
  assert(epub.readCachedProgress(0, .5f, value) && value == 50);
  assert(epub.readCachedProgress(1, 0, value) && value == 100);
  textFile = false;
  assert(epub.readCachedProgress(0, 0, value) && value == 0);
  assert(epub.readCachedProgress(1, .5f, value) && value == 40);
  assert(epub.readCachedProgress(1, -3.0f, value) && value == 20);
  assert(epub.readCachedProgress(1, 3.0f, value) && value == 60);
  assert(epub.readCachedProgress(2, 0, value) && value == 100);
  value = 77; assert(!epub.readCachedProgress(3, 0, value) && value == 77);
}
'''
with tempfile.TemporaryDirectory(prefix="home-progress-snapshot-") as temp:
    cpp = Path(temp) / "snapshot.cpp"
    exe = Path(temp) / "snapshot"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp),
                    "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("Protected and TXT Home progress checks passed")
