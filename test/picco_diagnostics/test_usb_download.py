"""Verify the USB handoff restores logging when the platform reset fails."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class UsbDownloadTest(unittest.TestCase):
    def test_failed_restart_restores_transport(self):
        with tempfile.TemporaryDirectory() as directory:
            temp = Path(directory)
            (temp / "BoardConfig.h").write_text("#define FREEINK_DEVICE_PICCO 1\n")
            (temp / "Arduino.h").write_text(
                "#pragma once\nstruct FakeSerial { void end(); void begin(unsigned long); "
                "void setTxTimeoutMs(unsigned); };\nextern FakeSerial Serial;\n"
            )
            (temp / "Logging.h").write_text(
                '#include "Arduino.h"\ninline FakeSerial& logSerial = Serial;\n'
                '#define Serial DONT_USE_RAW_SERIAL\n'
            )
            (temp / "esp32-hal-tinyusb.h").write_text(
                "enum restart_type_t { RESTART_BOOTLOADER = 2 };\n"
                "void usb_persist_restart(restart_type_t);\n"
            )
            (temp / "check.cpp").write_text(r'''
#include <cassert>
#include <vector>
#include "Arduino.h"
#include "HalSystem.h"
#include "esp32-hal-tinyusb.h"
std::vector<int> calls;
FakeSerial Serial;
void FakeSerial::end() { calls.push_back(1); }
void FakeSerial::begin(unsigned long baud) { assert(baud==115200); calls.push_back(3); }
void FakeSerial::setTxTimeoutMs(unsigned ms) { assert(ms==1); calls.push_back(4); }
void usb_persist_restart(restart_type_t mode) { assert(mode==RESTART_BOOTLOADER); calls.push_back(2); }
int main() {
  HalSystem::restartToUsbDownload();
  assert((calls==std::vector<int>{1,2,3,4}));
}
''')
            executable = temp / "usb-download-test"
            subprocess.run([
                "c++", "-std=c++20", "-DFREEINK_DEVICE_PICCO=1", "-I", str(temp),
                "-I", str(ROOT / "lib/hal"), str(ROOT / "lib/hal/HalUsbDownload.cpp"),
                str(temp / "check.cpp"), "-o", str(executable),
            ], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
