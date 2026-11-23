#pragma once

#include <cstdint>

enum class WifiConnectionOutcome { Pending, Connected, Failed, NetworkNotFound, TimedOut };

inline constexpr uint32_t WIFI_CONNECTION_TIMEOUT_MS = 15000;

namespace wifi {

bool isReady();
void enableStation();
void cancelJoin();
void stop();
void expireIdle(bool immediately = false);

// One station join for both the interactive picker and sleep-event delivery.
class Join {
  uint32_t startedAt = 0;

 public:
  void start(const char* ssid, const char* password);
  WifiConnectionOutcome poll(const char* ssid, uint32_t timeoutMs = WIFI_CONNECTION_TIMEOUT_MS) const;
};

// An activity keeps its station connection while it or its children need it.
// All session ownership changes and idle expiry run on the main loop task.
class Session {
  bool held = false;

 public:
  Session() = default;
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  ~Session() { release(); }

  void acquire();
  void release();
};

}  // namespace wifi
