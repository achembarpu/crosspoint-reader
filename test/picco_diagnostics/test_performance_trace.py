"""Exercise the bounded trace with deterministic time and task identities."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class PerformanceTraceTests(unittest.TestCase):
    def test_page_turn_timing_io_ownership_and_history(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            (tmp / "freertos").mkdir()
            (tmp / "BoardConfig.h").write_text("#pragma once\n#define FREEINK_DEVICE_PICCO 1\n")
            (tmp / "esp_timer.h").write_text("#pragma once\nlong long esp_timer_get_time();\n")
            (tmp / "freertos/FreeRTOS.h").write_text("""#pragma once
using portMUX_TYPE=int;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
""")
            (tmp / "freertos/task.h").write_text("#pragma once\nusing TaskHandle_t=void*;\nTaskHandle_t xTaskGetCurrentTaskHandle();\n")
            (tmp / "trace.cpp").write_text(r'''
#include <cassert>
#include <cstdint>
#include "HalPerformanceTrace.h"
using namespace HalPerformanceTrace;
long long clockUs = 0;
unsigned clockReads = 0;
void* task = reinterpret_cast<void*>(1);
long long esp_timer_get_time() { ++clockReads; return clockUs; }
void* xTaskGetCurrentTaskHandle() { return task; }
int main() {
  Sample sample;
  input(true); accepted(true);
  { RenderScope scope; rendered(); assert(ioStart()==0); }
  assert(clockReads==0);
  assert(!get(0, sample));
  setEnabled(true);
  clockUs=100; input(true);
  clockUs=120; accepted(true);
  clockUs=150;
  {
    RenderScope scope;
    clockUs=160; auto start=ioStart();
    clockUs=167; ioEnd(Io::Read, start, 100);
    task=reinterpret_cast<void*>(2);
    assert(ioStart()==0);
    task=reinterpret_cast<void*>(1);
    clockUs=170; start=ioStart();
    clockUs=180; ioEnd(Io::Display, start);
    start=ioStart(); clockUs=185; ioEnd(Io::PageLoad, start);
    start=ioStart(); clockUs=190; ioEnd(Io::PageDraw, start);
    start=ioStart(); clockUs=195; ioEnd(Io::FontPrewarm, start);
    rendered();
    clockUs=200;
  }
  assert(get(0, sample));
  assert(sample.sequence==1 && sample.forward && sample.rendered);
  assert(sample.inputTimeUs==100);
  assert(sample.inputToAcceptUs==20 && sample.acceptToRenderUs==30 && sample.renderUs==50);
  assert(sample.readUs==7 && sample.readBytes==100 && sample.reads==1);
  assert(sample.displayUs==10 && sample.displayCalls==1);
  assert(sample.pageLoadUs==5 && sample.pageLoads==1);
  assert(sample.pageDrawUs==5 && sample.pageDraws==1);
  assert(sample.fontPrewarmUs==5 && sample.fontPrewarms==1);
  input(false); accepted(false);
  { RenderScope scope; }
  assert(get(0, sample) && sample.sequence==1);
  input(false); input(true); accepted(true);
  { RenderScope scope; rendered(); }
  assert(get(0, sample) && sample.sequence==2 && sample.replacedInputs==1);
  for (int i=0; i<16; ++i) {
    ++clockUs; input(false); accepted(true);
    { RenderScope scope; rendered(); }
  }
  assert(!get(1, sample));
  assert(get(0, sample) && sample.sequence==18 && !sample.forward);
  assert(get(2, sample)==false && get(3, sample));
  input(true); accepted(true);
  {
    RenderScope scope;
    setEnabled(false);
    assert(ioStart()==0);
    setEnabled(true);
    assert(ioStart()==0);
    rendered();
  }
  assert(!get(0, sample));
  input(true); accepted(true);
  {
    RenderScope scope;
    clear();
    assert(ioStart()==0);
  }
  assert(!get(0, sample));
  clockUs=300;
  { StageScope background(Io::PageDraw); clockUs=330; }
  auto background=backgroundStats();
  assert(background.pageDrawUs==30 && background.pageDraws==1);
  {
    StageScope discarded(Io::PageLoad);
    clear();
    clockUs=350;
  }
  background=backgroundStats();
  assert(background.pageDraws==0 && background.pageLoads==0);
  clockUs=(1LL<<32)+100;
  input(true); clockUs+=20; accepted(true);
  clockUs+=30;
  { RenderScope scope; clockUs+=50; rendered(); }
  assert(get(0, sample) && sample.inputTimeUs==(1ULL<<32)+100);
  assert(sample.inputToAcceptUs==20 && sample.acceptToRenderUs==30 && sample.renderUs==50);
}
''')
            executable = tmp / "trace"
            subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                            "-I", str(ROOT / "lib/hal"), str(ROOT / "lib/hal/HalPerformanceTrace.cpp"),
                            str(tmp / "trace.cpp"), "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
