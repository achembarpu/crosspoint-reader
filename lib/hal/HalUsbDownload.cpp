#include <BoardConfig.h>

#if FREEINK_DEVICE_PICCO
#include <Arduino.h>
#include <Logging.h>
#include <esp32-hal-tinyusb.h>

#include "HalSystem.h"

void HalSystem::restartToUsbDownload() {
  logSerial.end();
  usb_persist_restart(RESTART_BOOTLOADER);
  // The API returns when it could not register its shutdown handler.
  logSerial.begin(115200);
  logSerial.setTxTimeoutMs(1);
}
#endif
