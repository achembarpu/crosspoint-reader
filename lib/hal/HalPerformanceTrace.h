#pragma once

#include <BoardConfig.h>

#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include <atomic>
#include <cstdint>

namespace HalPerformanceTrace {
enum class Io : uint8_t { Read, Seek, Write, Display, PageLoad, PageDraw, FontPrewarm };

struct Sample {
  uint64_t inputTimeUs = 0;
  uint32_t sequence = 0;
  uint32_t inputToAcceptUs = 0;
  uint32_t acceptToRenderUs = 0;
  uint32_t renderUs = 0;
  uint32_t readUs = 0, readBytes = 0, reads = 0;
  uint32_t seekUs = 0, seeks = 0;
  uint32_t writeUs = 0, writeBytes = 0, writes = 0;
  uint32_t displayUs = 0, displayCalls = 0;
  uint32_t pageLoadUs = 0, pageLoads = 0;
  uint32_t pageDrawUs = 0, pageDraws = 0;
  uint32_t fontPrewarmUs = 0, fontPrewarms = 0;
  uint32_t replacedInputs = 0;
  bool forward = false;
  bool rendered = false;
};

void setEnabled(bool enabled);
bool isEnabled();
void clear();
void input(bool forward);
void accepted(bool succeeded);
void rendered();
// Sequence zero selects the newest sample. Older samples may be overwritten.
bool get(uint32_t sequence, Sample& sample);
namespace detail {
extern std::atomic<bool> measuringIo;
uint64_t ioStartActive();
}  // namespace detail
inline uint64_t ioStart() { return detail::measuringIo.load(std::memory_order_relaxed) ? detail::ioStartActive() : 0; }
void ioEnd(Io operation, uint64_t started, int64_t bytes = 0);
struct BackgroundStats {
  uint32_t pageLoadUs = 0, pageLoads = 0;
  uint32_t pageDrawUs = 0, pageDraws = 0;
  uint32_t fontPrewarmUs = 0, fontPrewarms = 0;
};
BackgroundStats backgroundStats();
namespace detail {
uint64_t backgroundStart(Io operation, uint32_t& generation);
void backgroundEnd(Io operation, uint64_t started, uint32_t generation);
}  // namespace detail

class IoScope {
 public:
  explicit IoScope(Io operation) : operation(operation), started(ioStart()) {}
  ~IoScope() {
    if (started) ioEnd(operation, started);
  }
  IoScope(const IoScope&) = delete;
  IoScope& operator=(const IoScope&) = delete;

 private:
  Io operation;
  uint64_t started;
};

class StageScope {
 public:
  explicit StageScope(Io operation) : operation(operation), started(ioStart()) {
    if (!started) backgroundStarted = detail::backgroundStart(operation, backgroundGeneration);
  }
  ~StageScope() {
    if (started) ioEnd(operation, started);
    if (backgroundStarted) detail::backgroundEnd(operation, backgroundStarted, backgroundGeneration);
  }
  StageScope(const StageScope&) = delete;
  StageScope& operator=(const StageScope&) = delete;

 private:
  Io operation;
  uint64_t started;
  uint64_t backgroundStarted = 0;
  uint32_t backgroundGeneration = 0;
};

class RenderScope {
 public:
  RenderScope();
  ~RenderScope();
  RenderScope(const RenderScope&) = delete;
  RenderScope& operator=(const RenderScope&) = delete;

 private:
  bool active = false;
  uint32_t generation = 0;
};
}  // namespace HalPerformanceTrace
#endif
