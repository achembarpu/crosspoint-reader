#pragma once

#include <cstdint>
#include <string>

namespace HalSystem {
struct StackFrame {
  uint32_t sp;
  uint32_t spp[8];
};

void begin();

// Dump panic info to SD card if necessary
void checkPanic();
void clearPanic();

#if FREEINK_DEVICE_PICCO
// Caller holds exclusive serial-output ownership. Returns only on failure.
void restartToUsbDownload();
#endif

std::string getPanicInfo(bool full = false);
bool isRebootFromPanic();
}  // namespace HalSystem
