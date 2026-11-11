#pragma once

// HTTP and WebSocket callbacks run serially in the web server's loop. The
// activity must restart into recovery before allowing any other card access
// after needsRecovery() becomes true.
namespace transferadmission {
inline bool busy = false;
inline bool recoveryRequired = false;

inline bool tryBegin(bool webSocketBusy) {
  if (busy || recoveryRequired || webSocketBusy) return false;
  busy = true;
  return true;
}
inline void end() { busy = false; }
inline bool isBusy() { return busy; }
inline bool needsRecovery() { return recoveryRequired; }
inline void setRecoveryRequired() {
  recoveryRequired = true;
  busy = false;
}
inline void clearAfterRecovery() {
  recoveryRequired = false;
  busy = false;
}
}  // namespace transferadmission
