#pragma once

// HTTP and WebSocket callbacks run serially in the web server's loop. The
// activity must restart into recovery before allowing any other card access
// after needsRecovery() becomes true.
namespace transferadmission {
inline bool busy = false;
inline bool recoveryRequired = false;
inline const void* reservation = nullptr;

// Operations remain serialized by their caller as above. A multi-file owner
// may reserve that serial admission while invoking its own single-file PFRs.
inline bool tryReserve(const void* owner) {
  if (!owner || busy || recoveryRequired || reservation) return false;
  reservation = owner;
  return true;
}
inline void releaseReservation(const void* owner) {
  if (reservation == owner) reservation = nullptr;
}
inline bool tryBegin(bool webSocketBusy, const void* owner = nullptr) {
  if (busy || recoveryRequired || webSocketBusy || (reservation && reservation != owner)) return false;
  busy = true;
  return true;
}
inline void end() { busy = false; }
inline bool isBusy() { return busy || reservation; }
inline bool needsRecovery() { return recoveryRequired; }
inline void setRecoveryRequired() {
  recoveryRequired = true;
  busy = false;
  reservation = nullptr;
}
inline void clearAfterRecovery() {
  recoveryRequired = false;
  busy = false;
  reservation = nullptr;
}
}  // namespace transferadmission
