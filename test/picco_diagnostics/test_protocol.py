"""Run the real Picco command loop against a short-writing fake USB transport."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

STUBS = {
    "BoardConfig.h": "#pragma once\n#define FREEINK_DEVICE_PICCO 1\n",
    "GfxRenderer.h": """#pragma once
struct GfxRenderer { int getOrientation() const { return 0; } int getScreenWidth() const { return 480; }
  int getScreenHeight() const { return 800; } };""",
    "HalDisplay.h": """#pragma once
#include <cstdint>
struct HalDisplay { static constexpr int DISPLAY_WIDTH=800, DISPLAY_HEIGHT=480;
  uint8_t data[2]={0,255}; uint32_t getBufferSize() const { return 2; } uint8_t* getFrameBuffer() { return data; } };""",
    "HalMemory.h": """#pragma once
#include <memory>
#include <cstddef>
#include <cstdint>
struct HalMemory { struct Stats { size_t freeBytes=1, totalBytes=2, minFreeBytes=1, largestBlockBytes=1; };
  using PsramBuffer=std::unique_ptr<uint8_t[]>; static Stats getInternalHeap() { return {}; }
  static Stats getPsramHeap() { return {}; } static PsramBuffer allocatePsram(size_t n) { return PsramBuffer(new uint8_t[n]); } };""",
    "HalPerformanceTrace.h": (ROOT / "lib/hal/HalPerformanceTrace.h").read_text(),
    "HalSystem.h": "#pragma once\nnamespace HalSystem { void restartToUsbDownload(); }\n",
    "Logging.h": """#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
extern unsigned long nowMs;
extern bool outputLocked;
unsigned long millis(); void delay(unsigned long);
unsigned getCpuFrequencyMhz(); unsigned uxTaskGetStackHighWaterMark(void*);
bool tryLockSerialDiagnosticsOutput(); void unlockSerialDiagnosticsOutput();
void markSerialDiagnosticsLineDirty(); bool recoverSerialDiagnosticsOutput();
void setSerialDiagnosticsEnabled(bool);
struct FakeSerial { std::string input, output; size_t maxWrite=3;
  int available() { return static_cast<int>(input.size()); }
  int read() { char c=input.front(); input.erase(0,1); return c; }
  size_t write(const uint8_t* data, size_t size) { size_t n=size < maxWrite ? size : maxWrite;
    output.append(reinterpret_cast<const char*>(data), n); return n; } };
extern FakeSerial logSerial;""",
    "esp_timer.h": "#pragma once\ninline long long esp_timer_get_time() { return 100; }\n",
    "freertos/idf_additions.h": """#pragma once
using TaskHandle_t=void*;
struct TaskStatus_t { unsigned long ulRunTimeCounter=0; };
constexpr int pdFALSE=0, eInvalid=0;
inline void vTaskGetInfo(TaskHandle_t h, TaskStatus_t* s, int, int) { s->ulRunTimeCounter=h ? 222 : 111; }
inline unsigned long ulTaskGetIdleRunTimeCounterForCore(int) { return 1; }
""",
    "CrossPointSettings.h": """#pragma once
#include <cstdint>
struct Settings { uint8_t diagnosticsEnabled=1, performanceTraceEnabled=0; bool saveOk=true;
  bool saveToFile() { return saveOk; } };
extern Settings SETTINGS;""",
    "SilentRestart.h": "#pragma once\nvoid silentRestartByUser();\n",
    "activities/RenderLock.h": """#pragma once
struct RenderLock { enum class Mode { Try }; explicit RenderLock(Mode=Mode::Try) {} bool ownsLock() const { return true; } };""",
    "activities/ActivityManager.h": """#pragma once
enum class RemoteButton { None, Confirm, Back, Next, Previous };
struct ActivityManager { int clicks=0, cancels=0; bool home=true; bool diagnosticsReady() const { return true; }
  unsigned diagnosticsCompletedRenders() const { return 7; }
  unsigned diagnosticsRenderStackLowWater() const { return 4096; }
  void* diagnosticsRenderTaskHandle() const { return reinterpret_cast<void*>(1); }
  bool diagnosticsCanRestart() const { return home; }
  bool isForegroundHomeShown() const { return true; } const char* diagnosticsActivityName() const { return "Home"; }
  void diagnosticsCancelTouch() { ++cancels; } bool diagnosticsClick(RemoteButton) { ++clicks; return true; }
  bool diagnosticsTouch(int,int,int,int) { return true; } };""",
}

HARNESS = r'''
#include <cassert>
#include "Logging.h"
#include "CrossPointSettings.h"
#include "activities/ActivityManager.h"
#include "GfxRenderer.h"
#include "HalDisplay.h"
#include "HalPerformanceTrace.h"
#include "PiccoHeapProfile.h"
unsigned long nowMs=0;
bool outputLocked=false;
bool lineDirty=false;
int restarts=0;
int usbRestarts=0;
bool injectDuringUsbRestart=false;
FakeSerial logSerial;
Settings SETTINGS;
unsigned long millis() { return nowMs; }
void delay(unsigned long ms) { nowMs+=ms; }
unsigned getCpuFrequencyMhz() { return 240; }
unsigned uxTaskGetStackHighWaterMark(void*) { return 4096; }
bool tryLockSerialDiagnosticsOutput() { if (outputLocked) return false; outputLocked=true; return true; }
void unlockSerialDiagnosticsOutput() { assert(outputLocked); outputLocked=false; }
void markSerialDiagnosticsLineDirty() { lineDirty=true; }
bool recoverSerialDiagnosticsOutput() {
  if (!lineDirty) return true;
  const uint8_t newline='\n';
  if (logSerial.write(&newline, 1)!=1) return false;
  lineDirty=false;
  return true;
}
void setSerialDiagnosticsEnabled(bool) {}
void silentRestartByUser() { ++restarts; }
namespace HalSystem { void restartToUsbDownload() {
  ++usbRestarts;
  if (injectDuringUsbRestart) logSerial.input="D KEY next\n";
} }
namespace HalPerformanceTrace {
bool traceEnabled=false;
int clearCalls=0;
void setEnabled(bool value) { traceEnabled=value; }
void clear() { ++clearCalls; }
bool get(uint32_t sequence, Sample& s) {
  if (sequence>2) return false;
  s.sequence=sequence==2 ? UINT32_MAX : 1; s.rendered=true;
  if (sequence==2) {
    s.inputTimeUs=UINT64_MAX;
    s.inputToAcceptUs=s.acceptToRenderUs=s.renderUs=UINT32_MAX;
    s.readUs=s.readBytes=s.reads=s.seekUs=s.seeks=UINT32_MAX;
    s.writeUs=s.writeBytes=s.writes=s.displayUs=s.displayCalls=UINT32_MAX;
    s.replacedInputs=s.pageLoadUs=s.pageLoads=s.pageDrawUs=s.pageDraws=s.fontPrewarmUs=s.fontPrewarms=UINT32_MAX;
  }
  return true;
}
BackgroundStats backgroundStats() { return {}; }
}
namespace PiccoHeapProfile {
bool running=false;
Result start() { if (running) return Result::Busy; running=true; return Result::Ok; }
Result stop() { if (!running) return Result::NotRunning; running=false; return Result::Ok; }
void cancel() { running=false; }
Summary summary() { Summary s; s.active=running; s.groups=1; s.internalBytes=42; return s; }
bool group(size_t i, Group& g) { if (running || i) return false; g.bytes=42; g.allocations=2; g.stack[0]=0x123; return true; }
}
#include "PiccoDiagnostics.cpp"
int main() {
  ActivityManager activity;
  GfxRenderer renderer;
  HalDisplay display;
  logSerial.input="D CPU\n";
  for (int i=0; i<40 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag cpu 100 111 222\n");
  logSerial.output.clear();
  logSerial.input="D HEAP START\n";
  for (int i=0; i<40 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag heap_ok started\n" && PiccoHeapProfile::running);
  logSerial.output.clear();
  logSerial.input="D HEAP STOP\n";
  for (int i=0; i<40 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag heap_ok stopped\n" && !PiccoHeapProfile::running);
  logSerial.output.clear();
  logSerial.input="D HEAP GROUP 0\n";
  for (int i=0; i<40 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag heap_group 0 42 2 123 0 0 0\n");
  logSerial.output.clear();
  logSerial.input="D HEAP GROUP -1\n";
  for (int i=0; i<40 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag error heap_group\n");
  logSerial.output.clear();
  logSerial.input="D HEAP START\n";
  for (int i=0; i<40 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(PiccoHeapProfile::running);
  nowMs+=180000;
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(!PiccoHeapProfile::running);
  logSerial.output.clear();
  logSerial.input="D PERF ON\n";
  for (int i=0; i<30 && logSerial.output.find("@diag perf_status 1\n")==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(SETTINGS.performanceTraceEnabled && HalPerformanceTrace::traceEnabled);
  assert(logSerial.output=="@diag perf_status 1\n");
  logSerial.output.clear();
  logSerial.input="D PERF GET 1\n";
  for (int i=0; i<100 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag perf 1 0 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
  logSerial.output.clear();
  logSerial.input="D PERF GET 2\n";
  for (int i=0; i<150 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output.find("@diag perf 4294967295 18446744073709551615 ")==0);
  assert(logSerial.output.back()=='\n');
  logSerial.output.clear();
  logSerial.input="D PERF CLEAR\n";
  for (int i=0; i<30 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag perf_cleared\n" && HalPerformanceTrace::clearCalls==1);
  logSerial.output.clear();
  logSerial.input="D PERF OFF\n";
  for (int i=0; i<30 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag perf_status 0\n" && !HalPerformanceTrace::traceEnabled);
  logSerial.output.clear();
  SETTINGS.saveOk=false;
  logSerial.input="D PERF ON\n";
  for (int i=0; i<30 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag error save\n" && !SETTINGS.performanceTraceEnabled);
  SETTINGS.saveOk=true;
  logSerial.output.clear();
  SETTINGS.diagnosticsEnabled=0;
  logSerial.input="D PERF ON\n";
  for (int i=0; i<30 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag perf_status 1\n" && HalPerformanceTrace::traceEnabled);
  SETTINGS.diagnosticsEnabled=1;
  logSerial.output.clear();
  logSerial.input="D KEY next\n";
  assert(picco_diagnostics::poll(activity, renderer, display, 0));
  assert(activity.clicks==1 && logSerial.output.empty());
  assert(!picco_diagnostics::poll(activity, renderer, display, 0));
  assert(outputLocked && !tryLockSerialDiagnosticsOutput());
  for (int i=0; i<30 && logSerial.output.find('\n')==std::string::npos; ++i)
    assert(!picco_diagnostics::poll(activity, renderer, display, 0));
  assert(logSerial.output=="@diag key accepted\n" && !outputLocked && activity.clicks==1);
  logSerial.output.clear();
  logSerial.input="D RENDER\n";
  for (int i=0; i<30 && logSerial.output.find('\n')==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag render 7 1 4096\n");
  logSerial.output.clear();
  logSerial.maxWrite=3;
  logSerial.input="D STATUS\n";
  picco_diagnostics::poll(activity, renderer, display, 0);
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(outputLocked && logSerial.output=="@di");
  logSerial.maxWrite=0;
  nowMs+=2000;
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(!outputLocked && lineDirty);
  logSerial.maxWrite=3;
  assert(tryLockSerialDiagnosticsOutput() && recoverSerialDiagnosticsOutput());
  logSerial.output+="[log]\n";
  unlockSerialDiagnosticsOutput();
  logSerial.input="D STATUS\n";
  picco_diagnostics::poll(activity, renderer, display, 0);
  for (int i=0; i<30 && logSerial.output.find("@diag status 1\n")==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@di\n[log]\n@diag status 1\n" && !outputLocked);
  logSerial.output.clear();
  logSerial.input="D RESTART\n";
  picco_diagnostics::poll(activity, renderer, display, 0);
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@di" && restarts==0);
  activity.home=false;
  for (int i=0; i<30 && logSerial.output.find("return_home_first\n")==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@di\n@diag error return_home_first\n" && restarts==0 && !outputLocked);
  activity.home=true;
  logSerial.output.clear();
  logSerial.input="D RESTART\n";
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(restarts==0);
  for (int i=0; i<30 && restarts==0; ++i) picco_diagnostics::poll(activity, renderer, display, 0);
  assert(restarts==1 && logSerial.output=="@diag restarting\n" && !outputLocked);

  // A queued but unlocked reply must not survive a failed USB handoff.
  logSerial.output.clear();
  logSerial.input="D STATUS\n";
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(!outputLocked);
  assert(picco_diagnostics::restartToUsbDownload()==picco_diagnostics::UsbRestartResult::Failed);
  assert(usbRestarts==1 && !outputLocked && lineDirty);
  logSerial.input=std::string("\0\nD STATUS\n", 11);
  for (int i=0; i<30 && logSerial.output.find("@diag status 1\n")==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="\n@diag status 1\n");

  // A partially written reply owns the lock and must release it on failure.
  logSerial.output.clear();
  logSerial.input="D STATUS\n";
  picco_diagnostics::poll(activity, renderer, display, 0);
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(outputLocked && logSerial.output=="@di");
  assert(picco_diagnostics::restartToUsbDownload()==picco_diagnostics::UsbRestartResult::Failed);
  assert(usbRestarts==2 && !outputLocked && lineDirty);
  logSerial.input=std::string("\0\nD STATUS\n", 11);
  for (int i=0; i<30 && logSerial.output.find("@diag status 1\n")==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@di\n@diag status 1\n");

  // A partial input is discarded; NUL and newline safely resynchronize it.
  logSerial.output.clear();
  logSerial.input="D KEY ne";
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(picco_diagnostics::restartToUsbDownload()==picco_diagnostics::UsbRestartResult::Failed);
  logSerial.input=std::string("xt\0\nD STATUS\n", 13);
  for (int i=0; i<30 && logSerial.output.find("@diag status 1\n")==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(activity.clicks==1 && logSerial.output=="\n@diag status 1\n");

  // A command suffix arriving across the transport close must be discarded.
  logSerial.output.clear();
  injectDuringUsbRestart=true;
  assert(picco_diagnostics::restartToUsbDownload()==picco_diagnostics::UsbRestartResult::Failed);
  injectDuringUsbRestart=false;
  logSerial.input+=std::string("\0\nD STATUS\n", 11);
  for (int i=0; i<30 && logSerial.output.find("@diag status 1\n")==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(activity.clicks==1 && logSerial.output=="\n@diag status 1\n");

  // If another task owns the serial lock, do not close the transport.
  logSerial.output.clear();
  logSerial.input="D STATUS\n";
  picco_diagnostics::poll(activity, renderer, display, 0);
  assert(tryLockSerialDiagnosticsOutput());
  assert(picco_diagnostics::restartToUsbDownload()==picco_diagnostics::UsbRestartResult::Busy);
  assert(usbRestarts==4);
  unlockSerialDiagnosticsOutput();
  for (int i=0; i<30 && logSerial.output.find("@diag status 1\n")==std::string::npos; ++i)
    picco_diagnostics::poll(activity, renderer, display, 0);
  assert(logSerial.output=="@diag status 1\n");
}
'''


class ProtocolTests(unittest.TestCase):
    def test_partial_writes_timeout_and_restart(self):
        with tempfile.TemporaryDirectory() as path:
            directory = Path(path)
            for name, content in STUBS.items():
                target = directory / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(content)
            source = directory / "protocol.cpp"
            source.write_text(HARNESS)
            executable = directory / "protocol"
            subprocess.run(["c++", "-std=c++20", "-I", str(directory), "-I", str(ROOT / "src/util"),
                            str(source), "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
