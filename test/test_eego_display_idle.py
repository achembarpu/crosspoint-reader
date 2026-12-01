"""Exercise the real loop idle call sites with a controllable render lock."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
main = (ROOT / "src/main.cpp").read_text()
reader = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()

exclusive = main.split("  if (activityManager.requiresExclusiveStorageLoop()) {", 1)[1]
exclusive = exclusive.split("    activityManager.loop();", 1)[1].split("    if (activityManager.preventAutoSleep()) {", 1)[0]
normal = main.split("  bool skipLoopDelay = false;", 1)[1].split("  // Add delay at the end of the loop", 1)[0]

# All build calls run inside renderBook's render lock or backgroundBuildTick's
# successful try-lock. Keep an idle poll immediately before each build chunk.
build_lines = [line for line in reader.splitlines() if "section->buildSomeMore(" in line]
assert len(build_lines) == 4
for line in build_lines:
    before = reader.split(line, 1)[0].rstrip()
    assert before.endswith("#endif")
    assert before.rsplit("#if FREEINK_DEVICE_EEGO_A4", 1)[1].strip() == "display.controllerIdle();\n#endif"
assert "if (!lock.ownsLock() || overlay != Overlay::None || !backgroundBuildWanted()) return;" in reader

harness = r'''
#include <cassert>
int held = 0, polls = 0, delays = 0;
bool available = true;
struct RenderLock {
  enum class Mode { Try };
  bool locked;
  explicit RenderLock(Mode) : locked(available) { if (locked) ++held; }
  ~RenderLock() { if (locked) --held; }
  bool ownsLock() const { return locked; }
};
struct Display {
#if FREEINK_DEVICE_EEGO_A4
  void controllerIdle() { assert(held == 1); ++polls; }
#endif
} display;
struct Activity { bool skipLoopDelay() { assert(held == 1); return false; } } activityManager;
void delay(int) { ++delays; }
void exclusive() {
''' + exclusive + r'''
}
void normal() {
  bool skipLoopDelay = false;
''' + normal + r'''
  (void)skipLoopDelay;
}
int main() {
  available = false;
  exclusive(); normal();
  assert(polls == 0 && held == 0 && delays == 1);
  available = true;
  exclusive(); normal();
#if FREEINK_DEVICE_EEGO_A4
  assert(polls == 2);
#else
  assert(polls == 0);
#endif
  assert(held == 0 && delays == 1);
}
'''

with tempfile.TemporaryDirectory(prefix="eego-idle-") as temp:
    source = Path(temp) / "idle.cpp"
    source.write_text(harness)
    for enabled in (0, 1):
        output = Path(temp) / f"idle-{enabled}"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        f"-DFREEINK_DEVICE_EEGO_A4={enabled}", str(source), "-o", str(output)], check=True)
        subprocess.run([str(output)], check=True)
print("EEGO idle loop lock and build call-site checks passed")
