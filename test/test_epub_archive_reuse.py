"""Exercise the indexing archive gate from production with protected/open failures."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "lib/Epub/Epub.cpp").read_text()
opening = "  ZipFile zip(filepath);" + source.split("  // Keep size lookups and reads on the same open archive.", 1)[1].split("  ZipFile zip(filepath);", 1)[1].split("  // OPF Pass", 1)[0]
closing = source.split("  if (sharedZip && !zip.close()) {", 1)[1]
closing = "  if (sharedZip && !zip.close()) {" + closing.split('  LOG_DBG("EBP", "TOC pass completed', 1)[0]

# The shared path is used only when protection has already been checked; the
# fallback methods still route each encrypted entry through the decryptor.
stream = source.split("bool Epub::readItemContentsToStream(", 1)[1].split("bool Epub::extractItemToFile", 1)[0]
assert "decryptor && decryptor->isEncrypted(path)" in stream
assert "decryptor->decryptToSink(path, append, &out)" in stream
assert source.count("sharedZip->restartMemberSearch()") == 3

program = r'''
#include <cassert>
#include <string>
#define LOG_ERR(...) ((void)0)
int opened = 0, closed = 0;
bool failOpen = false, failClose = false;
struct ZipFile {
  explicit ZipFile(const std::string&) {}
  bool open() { ++opened; return !failOpen; }
  bool close() { ++closed; return !failClose; }
};
bool index(bool protectedBook) {
  std::string filepath = "archive";
  void* decryptor = protectedBook ? &opened : nullptr;
''' + opening + r'''
  if (protectedBook) assert(sharedZip == nullptr);
  else assert(sharedZip != nullptr);
''' + closing + r'''
  return true;
}
int main() {
  assert(index(true)); assert(opened == 0 && closed == 0);
  failOpen = true; assert(!index(false)); assert(opened == 1 && closed == 0);
  failOpen = false; failClose = true; assert(!index(false)); assert(opened == 2 && closed == 1);
  failClose = false; assert(index(false)); assert(opened == 3 && closed == 2);
}
'''
with tempfile.TemporaryDirectory(prefix="epub-archive-reuse-") as temp:
    source_file = Path(temp) / "gate.cpp"
    executable = Path(temp) / "gate"
    source_file.write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    str(source_file), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("EPUB archive reuse gate checks passed")
