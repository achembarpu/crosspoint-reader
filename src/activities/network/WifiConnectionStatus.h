#pragma once

#include <WiFi.h>

enum class WifiConnectionOutcome { Pending, Connected, Failed, NetworkNotFound, TimedOut };

// Saved and manually selected networks use the same all-channel scan. Give
// both enough time to associate; auto-connect remains interruptible by Confirm.
inline constexpr unsigned long WIFI_CONNECTION_TIMEOUT_MS = 15000;

inline WifiConnectionOutcome wifiConnectionOutcome(const wl_status_t status, const unsigned long elapsedMs,
                                                   const unsigned long timeoutMs) {
  if (status == WL_CONNECTED) return WifiConnectionOutcome::Connected;
  if (status == WL_CONNECT_FAILED) return WifiConnectionOutcome::Failed;
  // The ESP32 core can retry after reporting WL_NO_SSID_AVAIL.
  if (elapsedMs > timeoutMs) {
    return status == WL_NO_SSID_AVAIL ? WifiConnectionOutcome::NetworkNotFound : WifiConnectionOutcome::TimedOut;
  }
  return WifiConnectionOutcome::Pending;
}
