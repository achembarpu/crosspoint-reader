#include "PiccoHeapProfile.h"

#include <BoardConfig.h>

#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include <sdkconfig.h>

#if CONFIG_HEAP_TRACING_STANDALONE
#include <HalMemory.h>
#include <esp_heap_trace.h>
#include <esp_memory_utils.h>

#include <new>
#include <utility>

#include "HeapOwnerGroups.h"

namespace PiccoHeapProfile {
namespace {
constexpr size_t TRACE_CAPACITY = 2048;
constexpr size_t GROUP_CAPACITY = 512;
static_assert(CONFIG_HEAP_TRACING_STACK_DEPTH == 4, "Heap profile requires four stack frames");
using Groups = HeapOwnerGroups<GROUP_CAPACITY>;
HalMemory::PsramBuffer traceStorage;
HalMemory::PsramBuffer groupStorage;
Groups* groups = nullptr;
Summary last;
bool active = false;
}  // namespace

Result start() {
  if (active) return Result::Busy;
  if (!traceStorage) {
    auto trace = HalMemory::allocatePsram(sizeof(heap_trace_record_t) * TRACE_CAPACITY);
    auto groupMemory = HalMemory::allocatePsram(sizeof(Groups));
    if (!trace || !groupMemory) return Result::NoMemory;
    const auto rc = heap_trace_init_standalone(reinterpret_cast<heap_trace_record_t*>(trace.get()), TRACE_CAPACITY);
    if (rc != ESP_OK) return Result::TraceError;
    traceStorage = std::move(trace);
    groupStorage = std::move(groupMemory);
    groups = new (groupStorage.get()) Groups;
  }
  groups->clear();
  last = {};
  if (heap_trace_start(HEAP_TRACE_LEAKS) != ESP_OK) return Result::TraceError;
  active = true;
  return Result::Ok;
}

Result stop() {
  if (!active) return Result::NotRunning;
  if (heap_trace_stop() != ESP_OK) return Result::TraceError;
  active = false;
  heap_trace_summary_t trace = {};
  if (heap_trace_summary(&trace) != ESP_OK) return Result::TraceError;
  last = {};
  last.records = trace.count;
  last.capacity = trace.capacity;
  last.allocations = trace.total_allocations;
  last.frees = trace.total_frees;
  last.overflow = trace.has_overflowed;
  for (size_t i = 0; i < trace.count; ++i) {
    heap_trace_record_t record = {};
    if (heap_trace_get(i, &record) != ESP_OK) return Result::TraceError;
    if (!record.address || record.freed || !esp_ptr_internal(record.address)) continue;
    uintptr_t stack[4] = {};
    for (size_t j = 0; j < 4; ++j) stack[j] = reinterpret_cast<uintptr_t>(record.alloced_by[j]);
    groups->add(stack, static_cast<uint32_t>(record.size));
    last.internalBytes += static_cast<uint32_t>(record.size);
  }
  groups->sortByBytes();
  last.groups = groups->size();
  last.omittedBytes = groups->omittedBytes();
  last.omittedAllocations = groups->omittedAllocations();
  return Result::Ok;
}

void cancel() {
  if (active && heap_trace_stop() == ESP_OK) {
    active = false;
    last = {};
    groups->clear();
  }
}

Summary summary() {
  auto result = last;
  result.active = active;
  return result;
}

bool group(size_t index, Group& result) {
  if (active || !groups || index >= groups->size()) return false;
  const auto& src = (*groups)[index];
  result.bytes = src.bytes;
  result.allocations = src.allocations;
  for (size_t i = 0; i < 4; ++i) result.stack[i] = src.stack[i];
  return true;
}
}  // namespace PiccoHeapProfile
#else
namespace PiccoHeapProfile {
Result start() { return Result::Unsupported; }
Result stop() { return Result::Unsupported; }
void cancel() {}
Summary summary() { return {}; }
bool group(size_t, Group&) { return false; }
}  // namespace PiccoHeapProfile
#endif
#endif
