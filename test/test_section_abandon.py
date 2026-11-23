#!/usr/bin/env python3
"""Setup failures preserve a readable partial section for a later retry."""

import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "lib/Epub/Epub/Section.cpp").read_text()
begin = source.split("if (!build_->parser->beginParse()) {", 1)[1].split("  build_->totalBytes", 1)[0]
assert "abandonBuild(/*discardPartial=*/false)" in begin
cleanup = "void Section::abandonBuild(" + source.split("void Section::abandonBuild(", 1)[1].split(
    "\nvoid Section::stopBuildAfterReadFailure()", 1
)[0]

program = r"""
#include <cassert>
#include <cstring>
#include <memory>
#include <string>
struct FakeStorage {
  bool live = true, temp = true, html = true;
  bool exists(const char* path) const {
    return std::strcmp(path, "live") == 0 ? live : std::strcmp(path, "temp") == 0 ? temp : html;
  }
  bool remove(const char* path) {
    if (std::strcmp(path, "live") == 0) live = false;
    else if (std::strcmp(path, "temp") == 0) temp = false;
    else html = false;
    return true;
  }
} Storage;
struct File { bool open = true; explicit operator bool() const { return open; } void close() { open = false; } };
struct Parser { void abortParse() {} };
struct Css { void clear() {} };
struct Build { std::unique_ptr<Parser> parser = std::make_unique<Parser>();
  std::unique_ptr<Css> cssParser = std::make_unique<Css>();
  bool reusedHtml = false; std::string tmpHtmlPath = "html", outputPath = "temp"; };
struct Section {
  std::unique_ptr<Build> build_ = std::make_unique<Build>();
  File file;
  std::string filePath = "live";
  bool buildComplete_ = true, partial_ = true, hasPublishedCache_ = true;
  int partialPageCount_ = 20, pageCount = 20, builtPageCount_ = 3;
  void discardBuildSlot(const std::string& path) { file.close(); Storage.remove(path.c_str()); }
  void abandonBuild(bool discardPartial = true);
};
""" + cleanup + r"""
int main() {
  Section setupFailure;
  setupFailure.abandonBuild(false);
  assert(Storage.live && !Storage.temp && !Storage.html && !setupFailure.build_);
  assert(setupFailure.partial_ && setupFailure.pageCount == 20 && setupFailure.partialPageCount_ == 20);
  assert(!setupFailure.buildComplete_ && setupFailure.builtPageCount_ == 0);
  Storage = FakeStorage{};
  Section parseFailure;
  parseFailure.abandonBuild();
  assert(!Storage.live && !Storage.temp && !Storage.html && !parseFailure.build_);
  assert(!parseFailure.partial_ && parseFailure.pageCount == 0 && parseFailure.partialPageCount_ == 0);
}
"""
with tempfile.TemporaryDirectory(prefix="section-abandon-") as directory:
    path = Path(directory)
    (path / "test.cpp").write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    str(path / "test.cpp"), "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)
print("section setup failure preserves the prior partial")
