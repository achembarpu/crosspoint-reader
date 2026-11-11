"""Exercise the production sleep-event Wi-Fi wait with a wrapping 32-bit clock."""

import os
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "src/main.cpp").read_text()
start = source.index('    WiFi.begin(network.ssid.c_str(), network.password.c_str());')
start = source.index("\n", start) + 1
end = source.index("    if (WiFi.status() == WL_CONNECTED)", start)
wait_loop = source[start:end]

harness = r"""
#include <cassert>
#include <cstdint>
#include <limits>
constexpr int WL_CONNECTED = 1;
uint32_t now;
int waits;
int connectAfter;
struct FakeWifi {
  int status() const { return waits >= connectAfter ? WL_CONNECTED : 0; }
} WiFi;
uint32_t millis() { return now; }
void delay(uint32_t duration) { now += duration; ++waits; }
void waitForJoin() {
""" + wait_loop + r"""
}
int main() {
  now = 100; waits = 0; connectAfter = 101;
  waitForJoin(); assert(waits == 100);
  now = std::numeric_limits<uint32_t>::max() - 500; waits = 0; connectAfter = 101;
  waitForJoin(); assert(waits == 100);
  now = std::numeric_limits<uint32_t>::max() - 200; waits = 0; connectAfter = 5;
  waitForJoin(); assert(waits == 5);
  now = 0; waits = 0; connectAfter = 0;
  waitForJoin(); assert(waits == 0);
}
"""

with tempfile.TemporaryDirectory(prefix="sleep-wifi-timeout-") as directory:
    work = Path(directory)
    (work / "test.cpp").write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", str(work / "test.cpp"),
                    "-o", str(work / "test")], check=True)
    subprocess.run([str(work / "test")], check=True)
print("Sleep Wi-Fi join timeout handles normal, connected, and wraparound cases")
