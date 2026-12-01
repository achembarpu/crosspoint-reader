#!/usr/bin/env python3
"""A cache-clear exit must not resume a reader with unloaded metadata."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "src/activities/reader/EpubReaderActivity.cpp").read_text()
loop = source.split("void EpubReaderActivity::loop() {", 1)[1].split("  if (!epub) {", 1)[0]
render = source.split("void EpubReaderActivity::render(RenderLock&& lock) {", 1)[1].split(
    "  ReaderActivity::render(std::move(lock));", 1
)[0]

program = r"""
#include <cassert>
#include <functional>
enum class StrId { STR_OK_BUTTON, STR_SAVED_HIGHLIGHTS_UNAVAILABLE, STR_OVERSIZED_CLIPPINGS_NOTICE, STR_CLIPPINGS_STORAGE_UNAVAILABLE, STR_BOOKMARK_STORAGE_UNAVAILABLE, STR_BOOKMARK_RECOVERED };
struct Internationalization { const char* get(StrId) { return "test"; } } I18N;
struct RenderLock {};
struct Renderer { void clearScreen() {} };
struct OptionPopup { struct DeferredSelection { void run() {} }; };
struct Popup {
  bool active = false, dismiss = false;
  bool isActive() const { return active; }
  void handleInputDeferred(int&, const std::function<void()>&, OptionPopup::DeferredSelection&) {
    if (dismiss) active = false;
  }
  void processRender(Renderer&, int&) {}
  void showMessage(const char*, const char*, const char* const*, int, int, std::function<void(int)>) { active = true; }
};
struct Reader {
  Popup loadFailurePopup;
  Renderer renderer;
  int mappedInput = 0, home = 0, normalLoops = 0, normalRenders = 0;
  bool cacheClearExitPending = false, legacyClippingNoticePending = false, oversizedClippingNoticePending = false, clippingStorageNoticePending = false, bookmarkStorageNoticePending = false, bookmarkRecoveredNoticePending = false;
  void requestUpdate() {}
  void onGoHome() { ++home; }
  void loop() {
""" + loop + r"""
    ++normalLoops;
  }
  void render(RenderLock&& lock) {
""" + render + r"""
    (void)lock;
    ++normalRenders;
  }
};
int main() {
  Reader r;
  r.cacheClearExitPending = true;
  for (int i = 0; i < 3; ++i) { r.loop(); r.render(RenderLock{}); }
  assert(r.normalLoops == 0 && r.normalRenders == 0 && r.home == 0);
  r.loadFailurePopup.active = true;
  r.loop();
  assert(r.home == 0 && r.normalLoops == 0);
  r.loadFailurePopup.dismiss = true;
  r.loop();
  assert(r.home == 1 && r.normalLoops == 0);
  r.loop();
  assert(r.home == 1 && r.normalLoops == 0);
  r.cacheClearExitPending = false;
  r.loop(); r.render(RenderLock{});
  assert(r.normalLoops == 1 && r.normalRenders == 1);
}
"""
with tempfile.TemporaryDirectory(prefix="epub-cache-exit-") as directory:
    path = Path(directory)
    (path / "test.cpp").write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(path / "test.cpp"), "-o", str(path / "test")],
                   check=True)
    subprocess.run([str(path / "test")], check=True)
print("cache-clear failure and delayed transition cannot resume the reader")
