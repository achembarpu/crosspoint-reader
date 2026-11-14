#pragma once

#include <BoardConfig.h>

#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
class ActivityManager;
class GfxRenderer;
class HalDisplay;

namespace picco_diagnostics {
// Called on the main loop after input is sampled. Returns true for an injected click.
bool poll(ActivityManager& activity, GfxRenderer& renderer, HalDisplay& display, unsigned long maxLoopMs);
void syncEnabled();
enum class UsbRestartResult { Busy, Failed };
// Called on the main loop. Returns if serial is busy or the reset failed.
UsbRestartResult restartToUsbDownload();
}  // namespace picco_diagnostics
#endif
