#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
using esp_err_t = int;
using nvs_handle_t = int;
constexpr int ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1, ESP_FAIL = 2;
constexpr int NVS_READONLY = 0, NVS_READWRITE = 1;
namespace fake_nvs {
inline std::vector<uint8_t> committed, pending;
inline bool hasPending = false, failOpen = false, failSet = false, failCommit = false;
inline int commitsUntilFailure = -1;
inline void reset() {
  committed.clear();
  pending.clear();
  hasPending = failOpen = failSet = failCommit = false;
  commitsUntilFailure = -1;
}
}  // namespace fake_nvs
inline esp_err_t nvs_open(const char*, int mode, nvs_handle_t* h) {
  if (fake_nvs::failOpen) return ESP_FAIL;
  if (mode == NVS_READONLY && fake_nvs::committed.empty()) return ESP_ERR_NVS_NOT_FOUND;
  *h = 1;
  return ESP_OK;
}
inline esp_err_t nvs_get_blob(nvs_handle_t, const char*, void* p, size_t* size) {
  if (fake_nvs::committed.empty()) return ESP_ERR_NVS_NOT_FOUND;
  if (*size < fake_nvs::committed.size()) return ESP_FAIL;
  *size = fake_nvs::committed.size();
  memcpy(p, fake_nvs::committed.data(), *size);
  return ESP_OK;
}
inline esp_err_t nvs_set_blob(nvs_handle_t, const char*, const void* p, size_t size) {
  if (fake_nvs::failSet) return ESP_FAIL;
  const auto* bytes = static_cast<const uint8_t*>(p);
  fake_nvs::pending.assign(bytes, bytes + size);
  fake_nvs::hasPending = true;
  return ESP_OK;
}
inline esp_err_t nvs_erase_key(nvs_handle_t, const char*) {
  fake_nvs::pending.clear();
  fake_nvs::hasPending = true;
  return ESP_OK;
}
inline esp_err_t nvs_commit(nvs_handle_t) {
  if (fake_nvs::failCommit || fake_nvs::commitsUntilFailure == 0) return ESP_FAIL;
  if (fake_nvs::commitsUntilFailure > 0) --fake_nvs::commitsUntilFailure;
  if (fake_nvs::hasPending) fake_nvs::committed = fake_nvs::pending;
  fake_nvs::hasPending = false;
  return ESP_OK;
}
inline void nvs_close(nvs_handle_t) { fake_nvs::hasPending = false; }
