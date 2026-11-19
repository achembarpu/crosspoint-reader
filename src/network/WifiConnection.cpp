#include "WifiConnection.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_mac.h>

#include <cstdio>

#include "WifiConnectionStatus.h"

namespace wifi {
namespace {
unsigned users = 0;
bool idle = false;
uint32_t idleSince = 0;
constexpr uint32_t IDLE_MS = 15000;
}  // namespace

bool isReady() {
  return WiFi.getMode() == WIFI_STA && WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0);
}

void enableStation() {
  if (WiFi.getMode() == WIFI_STA) return;

  // WifiCredentialStore owns the device's saved networks.
  WiFi.persistent(false);
  uint8_t mac[6] = {};
  if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
    char hostname[sizeof("CrossPoint-Reader-") + 12];
    snprintf(hostname, sizeof(hostname), "CrossPoint-Reader-%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
    WiFi.setHostname(hostname);
  }
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);
}

void cancelJoin() {
  if (WiFi.getMode() == WIFI_STA) {
    WiFi.setAutoReconnect(false);
    WiFi.disconnect();
  }
}

void stop() {
  idle = false;
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.setAutoReconnect(false);
    WiFi.mode(WIFI_OFF);
  }
}

void Join::start(const char* ssid, const char* password) {
  enableStation();
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.setAutoReconnect(true);
  startedAt = millis();
  WiFi.begin(ssid, password && *password ? password : nullptr);
}

WifiConnectionOutcome Join::poll(const char* ssid, const uint32_t timeoutMs) const {
  const auto elapsed = static_cast<uint32_t>(millis() - startedAt);
  const auto status = WiFi.status();
  const bool ready = status == WL_CONNECTED && isReady() && WiFi.SSID() == ssid;
  return wifiConnectionOutcome(status, ready, elapsed, timeoutMs);
}

void Session::acquire() {
  if (held) return;
  held = true;
  ++users;
  idle = false;
}

void Session::release() {
  if (!held) return;
  held = false;
  if (--users != 0) return;

#if FREEINK_DEVICE_PICCO
  // Let the user switch from Network settings or another online tool without
  // another DHCP cycle. Tight boards release the radio heap immediately.
  if (isReady()) {
    WiFi.setSleep(true);
    idleSince = millis();
    idle = true;
    return;
  }
#endif
  stop();
}

void expireIdle(const bool immediately) {
  if (idle && (immediately || static_cast<uint32_t>(millis() - idleSince) >= IDLE_MS)) {
    stop();
  }
}

}  // namespace wifi
