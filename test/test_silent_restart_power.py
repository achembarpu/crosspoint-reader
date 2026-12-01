"""Exercise production restart, screenshot and power-release guards with fake input."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/main.cpp").read_text()
early_start = source.index("  if (isSilentReboot) {", source.index("  gpio.begin();"))
early = source[early_start:source.index("\n  powerManager.begin();", early_start)]
start = source.index("  if (resume == BootResume::Silent) {", source.index("// Resolve the single boot-presentation decision"))
setup = source[start:source.index("\n\n  allowSleepAt", start)]
guard_start = source.index("  if (wakePowerReleasePending && !isPowerGestureHeld()) {")
guard = source[guard_start:source.index("\n  }", guard_start) + 4]
input_start = source.index("  static bool screenshotButtonsReleased = true;")
input_guards = source[input_start:source.index("\n  const bool x4ProDoubleClickPwrLight", input_start)]
held_start = source.index("static bool isPowerGestureHeld() {")
held = source[held_start:source.index("\n}\n", held_start) + 3]
x4_start = source.index("bool handleX4ProFrontlightDoubleClick() {")
x4 = source[x4_start:source.index("\n}\n", x4_start) + 3]
harness = r'''
#include <cassert>
struct HalGPIO {
  static constexpr int BTN_POWER = 0, BTN_DOWN = 1;
  bool power = false, physical = false, down = false, released = false;
  unsigned long heldMs = 0;
  int samples = 0;
  void update() { ++samples; }
  bool isPressed(int button) const { return button == BTN_POWER ? power : down; }
  bool wasReleased(int button) const { return button == BTN_POWER && released; }
  bool isPowerButtonPhysicallyPressed() const { return physical; }
  unsigned long getPowerButtonHeldTime() const { return heldMs; }
} gpio;
struct { void requestUpdateAndWait() {} } activityManager;
void delay(int ms) { assert(ms == 10); }
enum class BootResume { Silent, Splash };
bool wakePowerReleasePending = false;
int actions = 0, screenshots = 0, lights = 0, renderer = 0;
struct RenderLock { ~RenderLock() {} };
struct ScreenshotUtil { static void takeScreenshot(int&) { ++screenshots; } };
struct { bool doubleClickPwrLight = false; unsigned threshold = 400;
         unsigned getPowerButtonDuration() const { return threshold; } } SETTINGS;
namespace BoardConfig { bool x4 = false; bool isX4Pro() { return x4; } }
unsigned long nowMs = 1000;
unsigned long millis() { return nowMs; }
unsigned long lastX4ProPowerClickAt = 0;
constexpr unsigned long X4PRO_POWER_DOUBLE_CLICK_MS = 500, X4PRO_POWER_CLICK_MAX_HOLD_MS = 300;
void toggleFrontlight() { ++lights; }
''' + held + x4 + r'''
void earlySetup(bool isSilentReboot) {
''' + early + r'''
}
void finishSetup(BootResume resume) {
''' + setup + r'''
}
void loopFrame() {
''' + guard + "\n" + input_guards + r'''
  if (gpio.released) ++actions;
}
void reset() {
  gpio = {}; wakePowerReleasePending = false; actions = screenshots = lights = 0;
  SETTINGS = {}; BoardConfig::x4 = false; nowMs = 1000; lastX4ProPowerClickAt = 0;
}
int main() {
  // The held input is sampled before the first loop and released after reboot.
  reset(); gpio.power = true;
  finishSetup(BootResume::Silent);
  assert(gpio.samples == 2);
  gpio.power = false; gpio.released = true; loopFrame();
  assert(actions == 0);
  gpio.released = false; loopFrame();
  gpio.power = true; loopFrame();
  gpio.power = false; gpio.released = true; loopFrame();
  assert(actions == 1);

  // A normal boot is untouched by silent-restart sampling.
  reset(); gpio.power = true; earlySetup(false);
  assert(gpio.samples == 0 && !wakePowerReleasePending);

  // A recovery screen can return from setup before the first paint.
  reset(); gpio.power = true; earlySetup(true);
  gpio.power = false; gpio.released = true; loopFrame();
  assert(actions == 0);

  // Shared confirm/power inputs can be physically held before logical Power.
  reset(); gpio.physical = true; earlySetup(true);
  loopFrame(); assert(wakePowerReleasePending);
  gpio.physical = false; gpio.released = true; loopFrame();
  assert(actions == 0 && !wakePowerReleasePending);

  // A pre-restart hold released during boot must not consume a later click.
  reset(); gpio.power = true; earlySetup(true);
  gpio.power = false; finishSetup(BootResume::Silent);
  gpio.power = true; loopFrame();
  gpio.power = false; gpio.released = true; loopFrame();
  assert(actions == 1);

  // A silent restart with no held key must not suppress a later click.
  reset(); earlySetup(true); finishSetup(BootResume::Silent);
  gpio.power = true; loopFrame();
  gpio.power = false; gpio.released = true; loopFrame();
  assert(actions == 1);

  // Existing deep-sleep wake release suppression remains in place.
  reset(); wakePowerReleasePending = true;
  gpio.released = true; loopFrame();
  assert(actions == 0 && !wakePowerReleasePending);

  // Power + Down still takes exactly one screenshot and consumes its release.
  reset(); gpio.power = gpio.down = true; loopFrame(); loopFrame();
  assert(screenshots == 1);
  gpio.power = false; gpio.released = true; gpio.heldMs = 450; loopFrame();
  assert(actions == 0);
  gpio.down = false; gpio.released = false; loopFrame();
  gpio.released = true; gpio.heldMs = 100; loopFrame();
  assert(actions == 1);

  // A hold crossing the actual configured threshold is not a short action.
  reset(); gpio.released = true; gpio.heldMs = 401; loopFrame();
  assert(actions == 0);
  gpio.heldMs = 400; loopFrame();
  assert(actions == 1);
  // Paper Mono's SDK reports a PMIC click held time of zero, including
  // when the sleep setting lowers the configured threshold to 10 ms.
  reset(); SETTINGS.threshold = 10; gpio.released = true; gpio.heldMs = 0; loopFrame();
  assert(actions == 1);

  // X4 Pro's two short clicks are evaluated before the 10 ms sleep guard.
  reset(); SETTINGS.threshold = 10; SETTINGS.doubleClickPwrLight = true; BoardConfig::x4 = true;
  gpio.released = true; gpio.heldMs = 100; loopFrame();
  nowMs += 200; loopFrame();
  assert(lights == 1 && actions == 0);
}
'''
with tempfile.TemporaryDirectory(prefix="silent-restart-power-") as temp:
    cpp = Path(temp) / "restart.cpp"
    exe = Path(temp) / "restart"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp),
                    "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("Silent-restart and power release checks passed")
