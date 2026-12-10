"""Check which held power gestures the reader accepts after a restart."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/main.cpp").read_text()
assert "SILENT_REBOOT_SUPPRESS_POWER" in source
assert "beginPowerInput(!isSilentReboot || suppressRestartPower, mappedInputManager.isPowerHeld())" in source
recovery_loop = source.split("  if (transferRecoveryMode) {", 1)[1].split("\n  }", 1)[0]
assert recovery_loop.index("wasPowerReleaseConsumed()") < recovery_loop.index("activityManager.loop()")

program = r"""
#include <cassert>
#include "util/PowerButtonInput.h"

int main() {
  PowerButtonInput power;
  power.begin(true, true);
  power.update(true, false, 700, 400);
  assert(!power.shouldSleep());
  power.update(false, true, 750, 400);
  assert(power.wasReleaseConsumed() && !power.wasShortReleased() && !power.shouldSleep());
  power.update(false, true, 50, 400);
  assert(power.wasShortReleased() && !power.wasReleaseConsumed());

  power.begin(false, true);
  power.update(false, true, 75, 400);
  assert(power.wasReleaseConsumed() && !power.wasShortReleased() && !power.shouldSleep());
  power.begin(false, true);
  power.update(true, false, 500, 400);
  assert(power.shouldSleep());

  power.begin(true, false);
  power.update(false, true, 50, 400);
  assert(power.wasShortReleased());
}
"""

with tempfile.TemporaryDirectory(prefix="silent-restart-power-") as directory:
    cpp = Path(directory) / "power.cpp"
    binary = Path(directory) / "power"
    cpp.write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "src"), str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
