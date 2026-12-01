"""Exercise the production EPUB protection dispatch, including text books."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "lib/Epub/Epub.cpp").read_text()
method = "bool Epub::openProtection() {" + source.split("bool Epub::openProtection() {", 1)[1].split(
    "\n}\n", 1)[0] + "\n}\n"
harness = r'''
#include <cassert>
#include <memory>
#include <string>
#define LOG_ERR(...) ((void)0)
#define LOG_DBG(...) ((void)0)
struct Txt {
  static bool isTxtOrMd(const std::string& path) { return path == "book.txt" || path == "book.md"; }
};
struct ContentDecryptor {};
int calls = 0;
bool fail = false, encrypted = false;
namespace freeink::content {
std::unique_ptr<ContentDecryptor> openProtectedBook(const std::string&, std::string& err) {
  ++calls;
  if (fail) err = "cannot inspect encryption manifest";
  return encrypted ? std::make_unique<ContentDecryptor>() : nullptr;
}
}
struct Epub {
  explicit Epub(const char* path) : filepath(path) {}
  std::string filepath, protectionError;
  std::unique_ptr<ContentDecryptor> decryptor;
  bool openProtection();
};
''' + method + r'''
int main() {
  Epub txt{"book.txt"}, markdown{"book.md"};
  fail = true;
  assert(txt.openProtection() && markdown.openProtection() && calls == 0);
  Epub invalid{"book.epub"};
  assert(!invalid.openProtection() && calls == 1 && !invalid.protectionError.empty());
  fail = false;
  Epub plain{"book.epub"};
  assert(plain.openProtection() && calls == 2 && !plain.decryptor);
  encrypted = true;
  Epub protectedBook{"book.epub"};
  assert(protectedBook.openProtection() && calls == 3 && protectedBook.decryptor);
}
'''
with tempfile.TemporaryDirectory(prefix="epub-protection-dispatch-") as temp:
    cpp = Path(temp) / "dispatch.cpp"
    exe = Path(temp) / "dispatch"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp),
                    "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("EPUB protection dispatch checks passed")
