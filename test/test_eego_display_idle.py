"""Exercise the real loop idle call sites with a controllable render lock."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
main = (ROOT / "src/main.cpp").read_text()
reader = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()

idle = "static void idleDisplayWhileAwake() {" + main.split("static void idleDisplayWhileAwake() {", 1)[1].split(
    "\n}", 1
)[0] + "\n}\n"
assert main.count("idleDisplayWhileAwake();") == 2
for line in [line for line in reader.splitlines() if "section->buildSomeMore(" in line]:
    before = reader.split(line, 1)[0].rstrip().splitlines()[-4:]
    assert any("display.controllerIdle();" in previous for previous in before)
assert "if (!lock.ownsLock() || overlay != Overlay::None || !backgroundBuildWanted()) return false;" in reader

harness = r"""
#include <cassert>
int held = 0, polls = 0;
bool available = true;
namespace BoardConfig {
bool isEegoA4() { return FREEINK_DEVICE_EEGO_A4; }
}
struct RenderLock {
  enum class Mode { Try };
  bool locked;
  explicit RenderLock(Mode) : locked(available) { if (locked) ++held; }
  ~RenderLock() { if (locked) --held; }
  bool ownsLock() const { return locked; }
};
struct Display { void controllerIdle() { assert(held == 1); ++polls; } } display;
struct Activity {
  bool busy = false;
  bool preventAutoSleep() const { return busy; }
} activityManager;
unsigned long lastInputTime = 0;
unsigned long now = 0;
unsigned long millis() { return now; }
""" + idle + r"""
int main() {
  available = false;
  idleDisplayWhileAwake();
  assert(polls == 0 && held == 0);
  available = true;
  idleDisplayWhileAwake();
  assert(polls == FREEINK_DEVICE_EEGO_A4 && held == 0);
  activityManager.busy = true;
  now = 30000;
  idleDisplayWhileAwake();
  assert(polls == 1 + FREEINK_DEVICE_EEGO_A4 && held == 0);
}
"""
with tempfile.TemporaryDirectory(prefix="eego-idle-") as temp:
    source = Path(temp) / "idle.cpp"
    source.write_text(harness)
    for enabled in (0, 1):
        output = Path(temp) / f"idle-{enabled}"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        f"-DFREEINK_DEVICE_EEGO_A4={enabled}", str(source), "-o", str(output)], check=True)
        subprocess.run([str(output)], check=True)
print("EEGO idle loop lock and build call-site checks passed")
