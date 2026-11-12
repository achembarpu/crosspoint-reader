#pragma once
#include <cstdint>
#include <cstring>
// The journal test models digest equality/mismatch; production uses wolfSSL SHA-256.
struct wc_Sha256 {
  uint64_t state = 1469598103934665603ULL;
};
inline int wc_InitSha256(wc_Sha256* hash) {
  *hash = {};
  return 0;
}
inline int wc_Sha256Update(wc_Sha256* hash, const uint8_t* data, uint32_t size) {
  for (uint32_t i = 0; i < size; ++i) hash->state = (hash->state ^ data[i]) * 1099511628211ULL;
  return 0;
}
inline int wc_Sha256Final(wc_Sha256* hash, uint8_t* output) {
  for (size_t i = 0; i < 32; ++i) output[i] = static_cast<uint8_t>(hash->state >> (8 * (i % 8)));
  return 0;
}
inline void wc_Sha256Free(wc_Sha256*) {}
