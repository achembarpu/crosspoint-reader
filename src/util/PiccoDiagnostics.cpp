#include "PiccoDiagnostics.h"

#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalMemory.h>
#include <HalPerformanceTrace.h>
#include <HalSystem.h>
#include <Logging.h>
#include <esp_timer.h>
#include <freertos/idf_additions.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>

#include "CrossPointSettings.h"
#include "DiagnosticLineReader.h"
#include "DiagnosticReplyBuffer.h"
#include "PiccoHeapProfile.h"
#include "SilentRestart.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"

namespace picco_diagnostics {
namespace {
DiagnosticLineReader lines;
DiagnosticReplyBuffer reply;
bool replyLocked = false;
bool restartAfterReply = false;
unsigned long replyStarted = 0;
constexpr unsigned long REPLY_TIMEOUT_MS = 2000;
HalMemory::PsramBuffer frame;
uint32_t frameSize = 0;
unsigned long frameTouched = 0;
constexpr unsigned long FRAME_TIMEOUT_MS = 60000;
constexpr unsigned long HEAP_PROFILE_TIMEOUT_MS = 180000;
unsigned long heapProfileStarted = 0;
constexpr size_t CHUNK_SIZE = 32;

void releaseFrame() {
  frame.reset();
  frameSize = 0;
}

uint32_t checksum(const uint8_t* data, size_t size) {
  uint32_t hash = 2166136261u;
  while (size--) hash = (hash ^ *data++) * 16777619u;
  return hash;
}

bool parseCoordinates(const char* text, int* coordinates, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    while (*text == ' ') ++text;
    if (*text == '\0') return false;
    errno = 0;
    char* end = nullptr;
    const long value = strtol(text, &end, 10);
    if (end == text || errno == ERANGE || value < INT_MIN || value > INT_MAX || (*end && *end != ' ')) return false;
    coordinates[i] = static_cast<int>(value);
    text = end;
  }
  while (*text == ' ') ++text;
  return *text == '\0';
}

bool execute(const char* command, ActivityManager& activity, GfxRenderer& renderer, HalDisplay& display,
             unsigned long maxLoopMs) {
  if (strcmp(command, "D STATUS") == 0) {
    reply.format("@diag status %u\n", SETTINGS.diagnosticsEnabled != 0);
    return false;
  }
  if (strcmp(command, "D ON") == 0 || strcmp(command, "D OFF") == 0) {
    const uint8_t previous = SETTINGS.diagnosticsEnabled;
    SETTINGS.diagnosticsEnabled = strcmp(command, "D ON") == 0;
    if (previous != SETTINGS.diagnosticsEnabled && !SETTINGS.saveToFile()) {
      SETTINGS.diagnosticsEnabled = previous;
      reply.format("@diag error save\n");
      return false;
    }
    syncEnabled();
    if (!SETTINGS.diagnosticsEnabled) activity.diagnosticsCancelTouch();
    reply.format("@diag status %u\n", SETTINGS.diagnosticsEnabled != 0);
    return false;
  }
  if (strcmp(command, "D PERF ON") == 0 || strcmp(command, "D PERF OFF") == 0) {
    const uint8_t previous = SETTINGS.performanceTraceEnabled;
    SETTINGS.performanceTraceEnabled = strcmp(command, "D PERF ON") == 0;
    if (previous != SETTINGS.performanceTraceEnabled && !SETTINGS.saveToFile()) {
      SETTINGS.performanceTraceEnabled = previous;
      reply.format("@diag error save\n");
      return false;
    }
    syncEnabled();
    reply.format("@diag perf_status %u\n", SETTINGS.performanceTraceEnabled != 0);
    return false;
  }
  if (strcmp(command, "D PERF STATUS") == 0) {
    reply.format("@diag perf_status %u\n", SETTINGS.performanceTraceEnabled != 0);
    return false;
  }
  if (strcmp(command, "D PERF CLEAR") == 0) {
    HalPerformanceTrace::clear();
    reply.format("@diag perf_cleared\n");
    return false;
  }
  if (!SETTINGS.diagnosticsEnabled) {
    reply.format("@diag error disabled\n");
    return false;
  }
  if (strcmp(command, "D PERF BACKGROUND") == 0) {
    const auto stats = HalPerformanceTrace::backgroundStats();
    reply.format("@diag perf_background %lu %lu %lu %lu %lu %lu\n", static_cast<unsigned long>(stats.pageLoadUs),
                 static_cast<unsigned long>(stats.pageLoads), static_cast<unsigned long>(stats.pageDrawUs),
                 static_cast<unsigned long>(stats.pageDraws), static_cast<unsigned long>(stats.fontPrewarmUs),
                 static_cast<unsigned long>(stats.fontPrewarms));
    return false;
  }
  if (strncmp(command, "D PERF GET ", 11) == 0) {
    const char* value = command + 11;
    char* end = nullptr;
    errno = 0;
    const unsigned long long sequence = strtoull(value, &end, 10);
    if (*value < '0' || *value > '9' || *end || errno == ERANGE || sequence > UINT32_MAX) {
      reply.format("@diag error invalid_sequence\n");
      return false;
    }
    HalPerformanceTrace::Sample sample;
    if (!HalPerformanceTrace::get(static_cast<uint32_t>(sequence), sample)) {
      reply.format("@diag perf none\n");
    } else {
      reply.format(
          "@diag perf %lu %llu %u %u %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu\n",
          static_cast<unsigned long>(sample.sequence), static_cast<unsigned long long>(sample.inputTimeUs),
          static_cast<unsigned>(sample.forward), static_cast<unsigned>(sample.rendered),
          static_cast<unsigned long>(sample.inputToAcceptUs), static_cast<unsigned long>(sample.acceptToRenderUs),
          static_cast<unsigned long>(sample.renderUs), static_cast<unsigned long>(sample.readUs),
          static_cast<unsigned long>(sample.readBytes), static_cast<unsigned long>(sample.reads),
          static_cast<unsigned long>(sample.seekUs), static_cast<unsigned long>(sample.seeks),
          static_cast<unsigned long>(sample.writeUs), static_cast<unsigned long>(sample.writeBytes),
          static_cast<unsigned long>(sample.writes), static_cast<unsigned long>(sample.displayUs),
          static_cast<unsigned long>(sample.displayCalls), static_cast<unsigned long>(sample.replacedInputs),
          static_cast<unsigned long>(sample.pageLoadUs), static_cast<unsigned long>(sample.pageLoads),
          static_cast<unsigned long>(sample.pageDrawUs), static_cast<unsigned long>(sample.pageDraws),
          static_cast<unsigned long>(sample.fontPrewarmUs), static_cast<unsigned long>(sample.fontPrewarms));
    }
    return false;
  }
  if (strcmp(command, "D STATE") == 0) {
    reply.format("@diag state %s %u %d %d %u\n", activity.diagnosticsActivityName(),
                 static_cast<unsigned>(renderer.getOrientation()), renderer.getScreenWidth(),
                 renderer.getScreenHeight(), activity.diagnosticsReady());
    return false;
  }
  if (strcmp(command, "D HEAP START") == 0 || strcmp(command, "D HEAP STOP") == 0) {
    const bool start = strcmp(command, "D HEAP START") == 0;
    const auto result = start ? PiccoHeapProfile::start() : PiccoHeapProfile::stop();
    switch (result) {
      case PiccoHeapProfile::Result::Ok:
        if (start) heapProfileStarted = millis();
        reply.format("@diag heap_ok %s\n", start ? "started" : "stopped");
        break;
      case PiccoHeapProfile::Result::Unsupported:
        reply.format("@diag error heap_unsupported\n");
        break;
      case PiccoHeapProfile::Result::Busy:
        reply.format("@diag error heap_busy\n");
        break;
      case PiccoHeapProfile::Result::NotRunning:
        reply.format("@diag error heap_not_running\n");
        break;
      case PiccoHeapProfile::Result::NoMemory:
        reply.format("@diag error heap_memory\n");
        break;
      case PiccoHeapProfile::Result::TraceError:
        reply.format("@diag error heap_trace\n");
        break;
    }
    return false;
  }
  if (strcmp(command, "D HEAP INFO") == 0) {
    const auto profile = PiccoHeapProfile::summary();
    reply.format("@diag heap_info %u %lu %lu %lu %lu %lu %lu %lu %lu %lu\n", static_cast<unsigned>(profile.active),
                 static_cast<unsigned long>(profile.records), static_cast<unsigned long>(profile.capacity),
                 static_cast<unsigned long>(profile.allocations), static_cast<unsigned long>(profile.frees),
                 static_cast<unsigned long>(profile.overflow), static_cast<unsigned long>(profile.groups),
                 static_cast<unsigned long>(profile.omittedBytes),
                 static_cast<unsigned long>(profile.omittedAllocations),
                 static_cast<unsigned long>(profile.internalBytes));
    return false;
  }
  if (strncmp(command, "D HEAP GROUP ", 13) == 0) {
    const char* value = command + 13;
    char* end = nullptr;
    errno = 0;
    const unsigned long index = strtoul(value, &end, 10);
    PiccoHeapProfile::Group group;
    if (*value < '0' || *value > '9' || *end || errno == ERANGE || !PiccoHeapProfile::group(index, group)) {
      reply.format("@diag error heap_group\n");
      return false;
    }
    reply.format("@diag heap_group %lu %lu %lu %lx %lx %lx %lx\n", index, static_cast<unsigned long>(group.bytes),
                 static_cast<unsigned long>(group.allocations), static_cast<unsigned long>(group.stack[0]),
                 static_cast<unsigned long>(group.stack[1]), static_cast<unsigned long>(group.stack[2]),
                 static_cast<unsigned long>(group.stack[3]));
    return false;
  }
  if (strcmp(command, "D CPU") == 0) {
    const TaskHandle_t renderTask = activity.diagnosticsRenderTaskHandle();
    if (!renderTask) {
      reply.format("@diag error cpu_unavailable\n");
      return false;
    }
    TaskStatus_t loopStatus = {}, renderStatus = {};
    vTaskGetInfo(nullptr, &loopStatus, pdFALSE, eInvalid);
    vTaskGetInfo(renderTask, &renderStatus, pdFALSE, eInvalid);
    reply.format("@diag cpu %llu %lu %lu\n", static_cast<unsigned long long>(esp_timer_get_time()),
                 static_cast<unsigned long>(loopStatus.ulRunTimeCounter),
                 static_cast<unsigned long>(renderStatus.ulRunTimeCounter));
    return false;
  }
  if (strcmp(command, "D RENDER") == 0) {
    const bool ready = activity.diagnosticsReady();
    reply.format("@diag render %lu %u %lu\n", static_cast<unsigned long>(activity.diagnosticsCompletedRenders()),
                 static_cast<unsigned>(ready),
                 static_cast<unsigned long>(ready ? activity.diagnosticsRenderStackLowWater() : 0));
    return false;
  }
  if (strcmp(command, "D STATS") == 0) {
    const auto ram = HalMemory::getInternalHeap();
    const auto psram = HalMemory::getPsramHeap();
    reply.format("@diag stats %lu %u %zu %zu %zu %zu %zu %zu %zu %zu %lu %u %s %llu %lu %lu\n", millis(),
                 getCpuFrequencyMhz(), ram.freeBytes, ram.totalBytes, ram.minFreeBytes, ram.largestBlockBytes,
                 psram.freeBytes, psram.totalBytes, psram.minFreeBytes, psram.largestBlockBytes, maxLoopMs,
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)), activity.diagnosticsActivityName(),
                 static_cast<unsigned long long>(esp_timer_get_time()),
                 static_cast<unsigned long>(ulTaskGetIdleRunTimeCounterForCore(0)),
                 static_cast<unsigned long>(ulTaskGetIdleRunTimeCounterForCore(1)));
    return false;
  }
  if (strcmp(command, "D RESTART") == 0) {
    if (!activity.diagnosticsCanRestart()) {
      reply.format("@diag error return_home_first\n");
      return false;
    }
    releaseFrame();
    restartAfterReply = reply.format("@diag restarting\n");
    return false;
  }
  if (strcmp(command, "D FRAME") == 0) {
    releaseFrame();
    if (!activity.diagnosticsReady()) {
      reply.format("@diag error busy\n");
      return false;
    }
    const uint32_t size = display.getBufferSize();
    auto copy = HalMemory::allocatePsram(size);
    if (!copy) {
      reply.format("@diag error memory\n");
      return false;
    }
    {
      RenderLock lock(RenderLock::Mode::Try);
      if (!lock.ownsLock() || !display.getFrameBuffer()) {
        reply.format("@diag error busy\n");
        return false;
      }
      memcpy(copy.get(), display.getFrameBuffer(), size);
    }
    frame = std::move(copy);
    frameSize = size;
    frameTouched = millis();
    reply.format("@diag frame %lu %u %u %u %08lx\n", static_cast<unsigned long>(size), HalDisplay::DISPLAY_WIDTH,
                 HalDisplay::DISPLAY_HEIGHT, static_cast<unsigned>(renderer.getOrientation()),
                 static_cast<unsigned long>(checksum(frame.get(), size)));
    return false;
  }
  if (strcmp(command, "D END") == 0) {
    releaseFrame();
    reply.format("@diag end\n");
    return false;
  }
  if (strncmp(command, "D READ ", 7) == 0) {
    char* end = nullptr;
    const unsigned long offset = strtoul(command + 7, &end, 10);
    if (!frame || end == command + 7 || *end != '\0' || offset >= frameSize) {
      reply.format("@diag error offset\n");
      return false;
    }
    const size_t count = std::min(CHUNK_SIZE, static_cast<size_t>(frameSize - offset));
    char line[96];
    int used = snprintf(line, sizeof(line), "@diag data %lu ", offset);
    static constexpr char HEX_DIGITS[] = "0123456789abcdef";
    for (size_t i = 0; i < count; ++i) {
      const uint8_t byte = frame.get()[offset + i];
      line[used++] = HEX_DIGITS[byte >> 4];
      line[used++] = HEX_DIGITS[byte & 15];
    }
    line[used++] = '\n';
    reply.format("%.*s", used, line);
    frameTouched = millis();
    return false;
  }
  if (strncmp(command, "D KEY ", 6) == 0) {
    RemoteButton button = RemoteButton::None;
    if (strcmp(command + 6, "confirm") == 0) button = RemoteButton::Confirm;
    if (strcmp(command + 6, "back") == 0) button = RemoteButton::Back;
    if (strcmp(command + 6, "next") == 0) button = RemoteButton::Next;
    if (strcmp(command + 6, "previous") == 0) button = RemoteButton::Previous;
    if (button == RemoteButton::None) {
      reply.format("@diag error key\n");
      return false;
    }
    if (!activity.diagnosticsClick(button)) {
      reply.format("@diag error busy\n");
      return false;
    }
    reply.format("@diag key accepted\n");
    return true;
  }
  if (strncmp(command, "D TAP ", 6) == 0 || strncmp(command, "D SWIPE ", 8) == 0) {
    int coordinates[4] = {};
    const bool tap = command[2] == 'T';
    if (!parseCoordinates(command + (tap ? 6 : 8), coordinates, tap ? 2 : 4)) {
      reply.format("@diag error coordinates\n");
      return false;
    }
    if (tap) {
      coordinates[2] = coordinates[0];
      coordinates[3] = coordinates[1];
    }
    if (!activity.diagnosticsTouch(coordinates[0], coordinates[1], coordinates[2], coordinates[3])) {
      reply.format("@diag error busy_or_coordinates\n");
      return false;
    }
    reply.format("@diag touch accepted\n");
    return true;
  }
  reply.format("@diag error command\n");
  return false;
}
}  // namespace

void syncEnabled() {
  setSerialDiagnosticsEnabled(SETTINGS.diagnosticsEnabled != 0);
  HalPerformanceTrace::setEnabled(SETTINGS.performanceTraceEnabled != 0);
  if (!SETTINGS.diagnosticsEnabled) {
    releaseFrame();
    PiccoHeapProfile::cancel();
  }
}

UsbRestartResult restartToUsbDownload() {
  // The main loop owns reply state; a queued reply may not have the lock yet.
  if (!replyLocked && !tryLockSerialDiagnosticsOutput()) return UsbRestartResult::Busy;
  reply.clear();
  replyLocked = false;
  restartAfterReply = false;
  releaseFrame();
  HalSystem::restartToUsbDownload();
  // The transport was reopened after a failed restart. Discard any old partial
  // input and finish a possibly truncated output line before the next reply.
  lines.discardUntilNewline();
  markSerialDiagnosticsLineDirty();
  unlockSerialDiagnosticsOutput();
  return UsbRestartResult::Failed;
}

bool poll(ActivityManager& activity, GfxRenderer& renderer, HalDisplay& display, unsigned long maxLoopMs) {
  syncEnabled();
  if (!SETTINGS.diagnosticsEnabled) activity.diagnosticsCancelTouch();
  if (frame && millis() - frameTouched >= FRAME_TIMEOUT_MS) releaseFrame();
  if (PiccoHeapProfile::summary().active && millis() - heapProfileStarted >= HEAP_PROFILE_TIMEOUT_MS)
    PiccoHeapProfile::stop();
  if (reply.pending()) {
    if (millis() - replyStarted >= REPLY_TIMEOUT_MS) {
      if (reply.sent()) markSerialDiagnosticsLineDirty();
      reply.clear();
      if (replyLocked) unlockSerialDiagnosticsOutput();
      replyLocked = false;
      restartAfterReply = false;
      return false;
    }
    if (!replyLocked) replyLocked = tryLockSerialDiagnosticsOutput();
    if (!replyLocked) return false;
    if (!recoverSerialDiagnosticsOutput()) return false;
    if (restartAfterReply && !activity.diagnosticsCanRestart()) {
      const bool partial = reply.sent() != 0;
      reply.clear();
      reply.format(partial ? "\n@diag error return_home_first\n" : "@diag error return_home_first\n");
      restartAfterReply = false;
    }
    const size_t written = logSerial.write(reinterpret_cast<const uint8_t*>(reply.data()), reply.remaining());
    reply.advance(written);
    if (!reply.pending()) {
      unlockSerialDiagnosticsOutput();
      replyLocked = false;
      if (restartAfterReply) {
        restartAfterReply = false;
        delay(100);
        RenderLock lock;
        silentRestartByUser();
      }
    }
    return false;
  }
  // Bound parsing work even if a connected host sends an endless partial line.
  for (unsigned i = 0; i < 64 && logSerial.available() > 0; ++i) {
    if (const char* line = lines.push(static_cast<char>(logSerial.read()))) {
      const bool acted = execute(line, activity, renderer, display, maxLoopMs);
      if (reply.pending()) replyStarted = millis();
      return acted;
    }
  }
  return false;
}
}  // namespace picco_diagnostics
#endif
