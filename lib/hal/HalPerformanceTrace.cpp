#include "HalPerformanceTrace.h"

#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>

namespace HalPerformanceTrace {
namespace detail {
std::atomic<bool> measuringIo{false};
}  // namespace detail
namespace {
std::atomic<bool> enabled{false};
std::atomic<uint32_t> generation{0};
uint32_t backgroundUs[3]{};
uint32_t backgroundCount[3]{};
portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
std::atomic<TaskHandle_t> owner{nullptr};
uint32_t nextSequence = 0;
uint32_t publishedSequence = 0;
uint64_t inputAt = 0, acceptedAt = 0, renderAt = 0;
uint32_t replaced = 0;
bool pending = false, armed = false, pendingForward = false;
Sample current;
constexpr uint32_t HISTORY_SIZE = 16;
Sample history[HISTORY_SIZE];

uint64_t now() { return static_cast<uint64_t>(esp_timer_get_time()); }

void clearLocked() {
  detail::measuringIo.store(false, std::memory_order_release);
  generation.fetch_add(1, std::memory_order_relaxed);
  for (size_t i = 0; i < 3; ++i) {
    backgroundUs[i] = 0;
    backgroundCount[i] = 0;
  }
  pending = armed = false;
  replaced = 0;
  for (auto& sample : history) sample = {};
  publishedSequence = 0;
}
}  // namespace

void setEnabled(bool value) {
  if (enabled.load(std::memory_order_relaxed) == value) return;
  portENTER_CRITICAL(&guard);
  if (enabled.load(std::memory_order_relaxed) != value) {
    enabled.store(value, std::memory_order_relaxed);
    if (value) {
      clearLocked();
    } else {
      detail::measuringIo.store(false, std::memory_order_release);
      generation.fetch_add(1, std::memory_order_relaxed);
      pending = armed = false;
      replaced = 0;
    }
  }
  portEXIT_CRITICAL(&guard);
}

bool isEnabled() { return enabled.load(std::memory_order_relaxed); }

void clear() {
  portENTER_CRITICAL(&guard);
  clearLocked();
  portEXIT_CRITICAL(&guard);
}

void input(bool forward) {
  if (!enabled.load(std::memory_order_relaxed)) return;
  const auto time = now();
  portENTER_CRITICAL(&guard);
  if (enabled.load(std::memory_order_relaxed)) {
    if (pending) ++replaced;
    inputAt = time;
    pendingForward = forward;
    pending = true;
    armed = false;
  }
  portEXIT_CRITICAL(&guard);
}

void accepted(bool succeeded) {
  if (!enabled.load(std::memory_order_relaxed)) return;
  const auto time = now();
  portENTER_CRITICAL(&guard);
  if (enabled.load(std::memory_order_relaxed) && pending) {
    armed = succeeded;
    if (succeeded)
      acceptedAt = time;
    else
      pending = false;
  }
  portEXIT_CRITICAL(&guard);
}

RenderScope::RenderScope() {
  if (!enabled.load(std::memory_order_relaxed)) return;
  uint64_t turnAcceptedAt = 0;
  portENTER_CRITICAL(&guard);
  if (enabled.load(std::memory_order_relaxed) && pending && armed) {
    current = {};
    current.sequence = ++nextSequence;
    if (!current.sequence) current.sequence = ++nextSequence;
    current.inputTimeUs = inputAt;
    current.inputToAcceptUs = static_cast<uint32_t>(acceptedAt - inputAt);
    turnAcceptedAt = acceptedAt;
    current.forward = pendingForward;
    current.replacedInputs = replaced;
    replaced = 0;
    pending = armed = false;
    active = true;
    generation = HalPerformanceTrace::generation.load(std::memory_order_relaxed);
  }
  portEXIT_CRITICAL(&guard);
  if (active) {
    renderAt = now();
    current.acceptToRenderUs = static_cast<uint32_t>(renderAt - turnAcceptedAt);
    owner.store(xTaskGetCurrentTaskHandle(), std::memory_order_relaxed);
    portENTER_CRITICAL(&guard);
    if (enabled.load(std::memory_order_relaxed) &&
        generation == HalPerformanceTrace::generation.load(std::memory_order_relaxed)) {
      detail::measuringIo.store(true, std::memory_order_release);
    } else {
      active = false;
    }
    portEXIT_CRITICAL(&guard);
  }
}

RenderScope::~RenderScope() {
  if (!active) return;
  detail::measuringIo.store(false, std::memory_order_release);
  current.renderUs = static_cast<uint32_t>(now() - renderAt);
  portENTER_CRITICAL(&guard);
  if (enabled.load(std::memory_order_relaxed) &&
      generation == HalPerformanceTrace::generation.load(std::memory_order_relaxed)) {
    history[(current.sequence - 1) % HISTORY_SIZE] = current;
    publishedSequence = current.sequence;
  }
  portEXIT_CRITICAL(&guard);
}

void rendered() {
  if (detail::measuringIo.load(std::memory_order_acquire) &&
      xTaskGetCurrentTaskHandle() == owner.load(std::memory_order_relaxed))
    current.rendered = true;
}

bool get(uint32_t sequence, Sample& sample) {
  portENTER_CRITICAL(&guard);
  if (!sequence) sequence = publishedSequence;
  sample = sequence ? history[(sequence - 1) % HISTORY_SIZE] : Sample{};
  portEXIT_CRITICAL(&guard);
  return sequence && sample.sequence == sequence;
}

BackgroundStats backgroundStats() {
  portENTER_CRITICAL(&guard);
  const BackgroundStats result{backgroundUs[0],    backgroundCount[0], backgroundUs[1],
                               backgroundCount[1], backgroundUs[2],    backgroundCount[2]};
  portEXIT_CRITICAL(&guard);
  return result;
}

uint64_t detail::backgroundStart(Io operation, uint32_t& scopeGeneration) {
  if (operation != Io::PageLoad && operation != Io::PageDraw && operation != Io::FontPrewarm) return 0;
  if (!enabled.load(std::memory_order_relaxed)) return 0;
  scopeGeneration = generation.load(std::memory_order_relaxed);
  return now() + 1;
}

void detail::backgroundEnd(Io operation, uint64_t started, uint32_t scopeGeneration) {
  size_t index = 0;
  switch (operation) {
    case Io::PageLoad:
      index = 0;
      break;
    case Io::PageDraw:
      index = 1;
      break;
    case Io::FontPrewarm:
      index = 2;
      break;
    default:
      return;
  }
  const auto elapsed = static_cast<uint32_t>(now() + 1 - started);
  portENTER_CRITICAL(&guard);
  if (enabled.load(std::memory_order_relaxed) && scopeGeneration == generation.load(std::memory_order_relaxed)) {
    backgroundUs[index] += elapsed;
    ++backgroundCount[index];
  }
  portEXIT_CRITICAL(&guard);
}

uint64_t detail::ioStartActive() {
  if (xTaskGetCurrentTaskHandle() != owner.load(std::memory_order_relaxed)) return 0;
  return static_cast<uint64_t>(esp_timer_get_time()) + 1;
}

void ioEnd(Io operation, uint64_t started, int64_t bytes) {
  if (!started) return;
  const auto elapsed = static_cast<uint32_t>(static_cast<uint64_t>(esp_timer_get_time()) + 1 - started);
  switch (operation) {
    case Io::Read:
      current.readUs += elapsed;
      ++current.reads;
      if (bytes > 0) current.readBytes += static_cast<uint32_t>(bytes);
      break;
    case Io::Seek:
      current.seekUs += elapsed;
      ++current.seeks;
      break;
    case Io::Write:
      current.writeUs += elapsed;
      ++current.writes;
      if (bytes > 0) current.writeBytes += static_cast<uint32_t>(bytes);
      break;
    case Io::Display:
      current.displayUs += elapsed;
      ++current.displayCalls;
      break;
    case Io::PageLoad:
      current.pageLoadUs += elapsed;
      ++current.pageLoads;
      break;
    case Io::PageDraw:
      current.pageDrawUs += elapsed;
      ++current.pageDraws;
      break;
    case Io::FontPrewarm:
      current.fontPrewarmUs += elapsed;
      ++current.fontPrewarms;
      break;
  }
}
}  // namespace HalPerformanceTrace
#endif
