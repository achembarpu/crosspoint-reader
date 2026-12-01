#!/usr/bin/env python3
"""Check that a partial chapter starts extending only when input is idle."""

import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "src/activities/reader/EpubReaderActivity.cpp").read_text()
reader_loop = source.split("void EpubReaderActivity::loop() {", 1)[1].split(
    "void EpubReaderActivity::", 1
)[0]
assert reader_loop.index("ReaderUtils::detectPageTurn(mappedInput)") < reader_loop.index("// At the watermark")
assert reader_loop.index("if (!prevTriggered && !nextTriggered)") < reader_loop.index("// At the watermark")
start = source.index("    {\n      RenderLock lock(RenderLock::Mode::Try);\n      // At the watermark")
end = source.index("\n#if FREEINK_DEVICE_PICCO\n    idleRasterTick();", start)
start_build = source[start:end]
start = source.index("bool EpubReaderActivity::pageTurn(bool isForwardTurn) {")
end = source.index("\nbool EpubReaderActivity::skipPages(", start)
page_turn = source[start:end].replace("EpubReaderActivity::", "TurnReader::", 1)

program = r"""
#include <cassert>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#define FREEINK_DEVICE_PICCO 0
#define LOG_ERR(...) ((void)0)
#define LOG_DBG(...) ((void)0)
struct RenderLock { enum class Mode { Try }; RenderLock() {} explicit RenderLock(Mode) {} bool ownsLock() const { return true; } };
struct ReaderRenderSpec {};
struct Settings { ReaderRenderSpec readerRenderSpec(int, int) const { return {}; } } SETTINGS;
namespace bleturner { bool holdsHeap() { return false; } void acknowledgeLinkNote() {} }
unsigned long millis() { return 1; }
struct Section {
  int currentPage = 20, pageCount = 35, calls = 0;
  bool building = false, partial = true, succeed = true;
  bool isBuilding() const { return building; }
  bool isPartial() const { return partial; }
  bool startBuild(const ReaderRenderSpec&) { ++calls; return succeed; }
};
struct Reader {
  enum class Overlay { None, Toolbar };
  static constexpr int PARTIAL_REBUILD_START_MARGIN = 15;
  Overlay overlay = Overlay::None;
  Section* section;
  int buildViewportWidth = 480, buildViewportHeight = 800;
  bool partialRebuildStartFailed = false, pending = false;
  bool hasPendingReaderInput() const { return pending; }
  void tick() {
""" + start_build + r"""
  }
};
struct Epub { int getSpineItemsCount() const { return 3; } };
struct TurnReader {
  std::unique_ptr<Section> section;
  Epub* epub;
  int currentSpineIndex = 1, nextPageNumber = 0;
  unsigned long lastPageTurnTime = 0;
  std::optional<uint16_t> pendingPageJump;
  std::atomic<bool> idlePrewarmBackward{false};
  void clearDeferredReposition() {}
  bool pageTurn(bool);
};
""" + page_turn + r"""
int main() {
  Section section;
  Reader reader{Reader::Overlay::Toolbar, &section};
  reader.tick();
  assert(section.calls == 0);
  reader.overlay = Reader::Overlay::None;
  reader.pending = true;
  reader.tick();
  assert(section.calls == 0);
  reader.pending = false;
  reader.tick();
  assert(section.calls == 1);
  section.currentPage = 19;
  reader.tick();
  assert(section.calls == 1);
  section.currentPage = 20;
  section.succeed = false;
  reader.tick();
  assert(section.calls == 2 && reader.partialRebuildStartFailed);
  reader.tick();
  assert(section.calls == 2);
  Epub epub;
  TurnReader partial{std::make_unique<Section>(), &epub, 1, 0, 0, std::nullopt};
  partial.section->currentPage = 34;
  assert(partial.pageTurn(true));
  assert(!partial.idlePrewarmBackward.load());
  assert(partial.section && partial.section->currentPage == 35 && partial.currentSpineIndex == 1);
  TurnReader complete{std::make_unique<Section>(), &epub, 1, 0, 0, std::nullopt};
  complete.section->partial = false;
  complete.section->currentPage = 34;
  assert(complete.pageTurn(true));
  assert(!complete.section && complete.currentSpineIndex == 2);
}
"""
with tempfile.TemporaryDirectory(prefix="epub-partial-start-") as directory:
    path = Path(directory)
    (path / "test.cpp").write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    str(path / "test.cpp"), "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)
print("partial chapter extension waits for idle and retries once")
