"""Exercise the actual mapped-input diagnostic touch methods with a fake GPIO."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = (ROOT / "src/MappedInputManager.cpp").read_text()


def method(start, end):
    return start + SOURCE.split(start, 1)[1].split(end, 1)[0]


class TouchTests(unittest.TestCase):
    def test_touch_frames_and_physical_input_ownership(self):
        methods = "\n".join([
            method("void MappedInputManager::update(", "bool MappedInputManager::isNavDirectionSwapped("),
            method("void MappedInputManager::rememberTouchHeldTime(", "bool MappedInputManager::wasScreenLongPress("),
            method("bool MappedInputManager::isScreenTouchHeld(", "MappedInputManager::RowTouch MappedInputManager::rowTouch("),
            method("bool MappedInputManager::injectRemoteClick(", "bool MappedInputManager::wasLongPressed("),
            method("bool MappedInputManager::isPressed(", "MappedInputManager::Labels MappedInputManager::mapLabels("),
        ])
        gpio = r'''
#pragma once
#include <cstdint>
struct HalGPIO {
  static constexpr uint8_t BTN_BACK=0, BTN_CONFIRM=1, BTN_LEFT=2, BTN_RIGHT=3, BTN_UP=4, BTN_DOWN=5, BTN_POWER=6;
  bool pressed=false, released=false, held=false, touchActive=false;
  unsigned long touchDuration=1200;
  void update() {}
  bool wasAnyPressed() const { return pressed; }
  bool wasAnyReleased() const { return released; }
  bool wasPressed(uint8_t) const { return pressed; }
  bool wasReleased(uint8_t) const { return released; }
  bool isPressed(uint8_t) const { return held; }
  bool isCapacitivePagePressed(uint8_t) const { return false; }
  unsigned long getHeldTime() const { return 900; }
  unsigned long getPowerButtonHeldTime() const { return 0; }
  unsigned long lastTouchHeldMs() const { return touchDuration; }
  bool wasCapacitivePagePressed() const { return false; }
  bool hasHomeKey() const { return false; }
  bool wasHomeKeyTapped() const { return false; }
  bool wasHomeKeyLongPressed() const { return false; }
  bool wasHomeKeyPressed() const { return false; }
  bool hasTouch() const { return true; }
  bool wasTouchActivity() const { return touchActive; }
  bool isTouchHeldAt(float&, float&) const { return touchActive; }
  bool wasTouchTap(float&, float&) const { return false; }
  bool wasTouchDown(float&, float&) const { return false; }
  bool isTouchTapCandidate(float&, float&, unsigned long&) const { return false; }
  bool wasTouchReleased() const { return false; }
};
'''
        harness = r'''
#include <cassert>
#include <cstdlib>
#include "MappedInputManager.h"
class GfxRenderer {
 public:
  int getScreenWidth() const { return 480; }
  int getScreenHeight() const { return 800; }
  void tapToLogical(float, float, int&, int&) const {}
};
struct HeaderBackTapTarget { static bool contains(int, int) { return false; } };
unsigned long millis() { return 1000; }
constexpr unsigned long TOUCH_DOWN_SELECT_DELAY_MS = 90, TOUCH_HELD_OVERRIDE_WINDOW_MS = 250;
struct CrossPointSettings {
  enum { VIBRATION_OFF, VIBRATION_TOUCH_PAGE };
  enum { IGNORE=0, PWR_BOOKMARK=7, PWR_SYNC=8, PWR_READER_MENU=9 };
  int shortPwrBtn=IGNORE, vibration=VIBRATION_OFF, hapticIntensity=0;
  int homeButtonTapAction=0, homeButtonDoubleTapAction=0, homeButtonLongPressAction=0;
  unsigned getPowerButtonDuration() const { return 400; }
} SETTINGS;
struct HalHaptics {
  static void feedback(bool, bool, int) {}
  static void longPress(bool, int) {}
};
bool MappedInputManager::mapButton(Button b, bool (HalGPIO::*fn)(uint8_t) const) const {
  return (gpio.*fn)(static_cast<uint8_t>(b));
}
bool MappedInputManager::wasBackGesture() const { return false; }
MappedInputManager::SwipeDir MappedInputManager::wasSwipe(int*, int*) const { return SwipeDir::None; }
''' + methods + r'''
int main() {
  HalGPIO gpio;
  GfxRenderer renderer;
  MappedInputManager input(gpio, renderer);
  int x=0, y=0;
  assert(input.lastTouchHeldMs() == 1200);
  assert(input.injectDiagnosticTouch(100, 100, 100, 100));
  assert(input.wasScreenTouchDown(x, y));
  input.update();
  assert(input.wasScreenTapped(x, y));
  assert(input.lastTouchHeldMs() == 0 && input.getHeldTime() == 0);
  input.update();
  assert(!input.wasScreenTapped(x, y));
  assert(input.injectDiagnosticTouch(100, 100, 200, 100));
  assert(input.wasScreenTouchPressed(x, y));
  assert(!input.wasScreenTouchDown(x, y));
  input.update();
  assert(!input.wasScreenTapped(x, y));
  assert(input.wasScreenTouchReleased());
  input.update();
  assert(!input.injectDiagnosticTouch(100, 100, 159, 100));
  assert(input.injectDiagnosticTouch(100, 100, 100, 100));
  input.cancelDiagnosticTouch();
  assert(input.wasScreenTouchReleased() && !input.wasScreenTapped(x, y));
  input.update();
  gpio.released=true;
  assert(!input.canInjectDiagnosticInput());
  gpio.released=false;
  assert(input.injectDiagnosticTouch(100, 100, 100, 100));
  gpio.pressed=true;
  input.update();
  assert(input.wasScreenTouchReleased() && !input.wasScreenTapped(x, y));
  gpio.pressed=false;
  input.update();
  gpio.held=true;
  assert(!input.canInjectDiagnosticInput());
  gpio.held=false;
  gpio.touchActive=true;
  assert(!input.canInjectDiagnosticInput());
}
'''
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            (directory / "HalGPIO.h").write_text(gpio)
            source = directory / "touch.cpp"
            source.write_text(harness)
            executable = directory / "touch"
            subprocess.run(["c++", "-std=c++20", "-DFREEINK_DEVICE_PICCO=1", "-DFREEINK_CAP_TOUCH=0",
                            "-I", str(directory), "-I", str(ROOT / "src"), str(source), "-o", str(executable)],
                           check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
