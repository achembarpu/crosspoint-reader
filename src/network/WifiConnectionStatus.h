#pragma once

#include <WiFi.h>

#include "WifiConnection.h"

inline WifiConnectionOutcome wifiConnectionOutcome(const wl_status_t status, const bool ready, const uint32_t elapsedMs,
                                                   const uint32_t timeoutMs) {
  if (ready) return WifiConnectionOutcome::Connected;
  // The previous attempt's failure can still be queued when a new one starts.
  if (status == WL_CONNECT_FAILED && elapsedMs >= 300) return WifiConnectionOutcome::Failed;
  // The ESP32 core can retry after reporting WL_NO_SSID_AVAIL.
  if (elapsedMs > timeoutMs) {
    return status == WL_NO_SSID_AVAIL ? WifiConnectionOutcome::NetworkNotFound : WifiConnectionOutcome::TimedOut;
  }
  return WifiConnectionOutcome::Pending;
}
