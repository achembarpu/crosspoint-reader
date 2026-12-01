#!/usr/bin/env python3
"""Exercise the idle-loop raw button probe for digital and ladder boards."""

import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "lib/hal/HalGPIO.cpp").read_text()
probe = "bool HalGPIO::rawInputActive()" + source.split("bool HalGPIO::rawInputActive()", 1)[1].split(
    "\n#if FREEINK_DEVICE_PICCO", 1
)[0]

program = r"""
#include <cassert>
#include <cstdint>
#define FREEINK_DEVICE_LILYGO 0
#define LOW 0
namespace BoardConfig {
enum class InputStyle { XteinkAdcLadder, OnePageAdcLadder, DigitalButtons };
struct Input { int8_t back, confirm, left, right, up, down; };
struct Profile { InputStyle inputStyle; Input input; };
Profile ACTIVE;
}
int lowPin = -1;
int reads = 0;
int digitalRead(int pin) { ++reads; return pin == lowPin ? LOW : 1; }
struct InputManager {
  struct ButtonAdcSample { int raw = -1; };
  bool power = false, ladder = false;
  bool isPowerButtonPhysicallyPressed() { return power; }
  bool isAdcLadderPhysicallyPressed() { return ladder; }
  void readButtonAdc(ButtonAdcSample& a, ButtonAdcSample&) { a.raw = ladder ? 1000 : 4095; }
};
struct HalGPIO { InputManager inputMgr; bool rawInputActive(); };
""" + probe + r"""
int main() {
  HalGPIO gpio;
  BoardConfig::ACTIVE = {BoardConfig::InputStyle::DigitalButtons, {1, 2, 3, 4, 5, 6}};
  for (int pin = 1; pin <= 6; ++pin) {
    lowPin = pin; reads = 0;
    assert(gpio.rawInputActive());
    assert(reads > 0);
  }
  lowPin = -1;
  assert(!gpio.rawInputActive());
  gpio.inputMgr.power = true;
  assert(gpio.rawInputActive());
  gpio.inputMgr.power = false;
  BoardConfig::ACTIVE = {BoardConfig::InputStyle::XteinkAdcLadder, {0, 1, 2, 3, 4, 5}};
  lowPin = 1; reads = 0;
  assert(!gpio.rawInputActive());
  assert(reads == 0);
  gpio.inputMgr.ladder = true;
  assert(gpio.rawInputActive());
  BoardConfig::ACTIVE = {BoardConfig::InputStyle::OnePageAdcLadder, {-1, -1, -1, -1, 6, 9}};
  gpio.inputMgr.ladder = false;
  lowPin = 9;
  assert(gpio.rawInputActive());
  lowPin = -1;
  gpio.inputMgr.ladder = true;
  assert(gpio.rawInputActive());
}
"""

with tempfile.TemporaryDirectory(prefix="raw-input-") as temp:
    cpp, executable = Path(temp) / "test.cpp", Path(temp) / "test"
    cpp.write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
