"""Check heap trace lifetime, failure handling and owner aggregation."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class HeapProfileTests(unittest.TestCase):
    def test_capture_and_reuse(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            stubs = {
                "BoardConfig.h": "#pragma once\n#define FREEINK_DEVICE_PICCO 1\n",
                "sdkconfig.h": "#pragma once\n#define CONFIG_HEAP_TRACING_STANDALONE 1\n#define CONFIG_HEAP_TRACING_STACK_DEPTH 4\n",
                "HalMemory.h": """#pragma once
#include <memory>
#include <cstdint>
extern bool failAllocation;
struct HalMemory { using PsramBuffer=std::unique_ptr<uint8_t[]>;
 static PsramBuffer allocatePsram(size_t n) { return failAllocation ? nullptr : PsramBuffer(new uint8_t[n]); } };""",
                "esp_memory_utils.h": "#pragma once\ninline bool esp_ptr_internal(void* p) { return (unsigned long)p < 1000; }\n",
                "esp_heap_trace.h": """#pragma once
#include <cstddef>
#define ESP_OK 0
#define HEAP_TRACE_LEAKS 1
struct heap_trace_record_t { void* address; size_t size; bool freed; void* alloced_by[4]; };
struct heap_trace_summary_t { size_t count,capacity,total_allocations,total_frees,has_overflowed; };
int heap_trace_init_standalone(heap_trace_record_t*,size_t);
int heap_trace_start(int); int heap_trace_stop(); int heap_trace_summary(heap_trace_summary_t*);
int heap_trace_get(size_t,heap_trace_record_t*);""",
            }
            for name, content in stubs.items():
                (path / name).write_text(content)
            (path / "test.cpp").write_text(r'''
#include "PiccoHeapProfile.h"
#include "esp_heap_trace.h"
#include <cassert>
using namespace PiccoHeapProfile;
bool failAllocation = true;
int initCount=0, starts=0;
int heap_trace_init_standalone(heap_trace_record_t*, size_t n) { ++initCount; assert(n==2048); return 0; }
int heap_trace_start(int) { ++starts; return 0; }
int heap_trace_stop() { return 0; }
int heap_trace_summary(heap_trace_summary_t* out) { *out={4,2048,9,5,1}; return 0; }
int heap_trace_get(size_t i, heap_trace_record_t* out) {
  *out={reinterpret_cast<void*>(i==2 ? 2000 : i+1), (i+1)*10, i==3,
        {reinterpret_cast<void*>(i==1 ? 8 : 7),nullptr,nullptr,nullptr}};
  return 0;
}
int main() {
  assert(stop()==Result::NotRunning);
  assert(start()==Result::NoMemory && initCount==0);
  failAllocation=false;
  assert(start()==Result::Ok && initCount==1 && summary().active);
  assert(start()==Result::Busy);
  assert(stop()==Result::Ok);
  auto s=summary(); assert(!s.active && s.records==4 && s.overflow==1 && s.internalBytes==30 && s.groups==2);
  Group g; assert(group(0,g) && g.bytes==20 && g.stack[0]==8); assert(!group(2,g));
  assert(start()==Result::Ok && initCount==1 && starts==2);
  assert(!group(0,g));
  assert(stop()==Result::Ok);
}
''')
            exe = path / "test"
            subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(path),
                            "-I", str(ROOT / "src/util"), str(ROOT / "src/util/PiccoHeapProfile.cpp"),
                            str(path / "test.cpp"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
