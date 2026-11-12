#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>
using esp_err_t = int;
using nvs_handle_t = int;
constexpr int ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1, ESP_FAIL = 2;
constexpr int NVS_READONLY = 0, NVS_READWRITE = 1;
namespace lcp_test_nvs {
inline std::map<std::string, std::vector<uint8_t>> records;
inline std::map<int, std::string> handles;
inline std::map<int, std::vector<uint8_t>> pending;
inline std::string failCommitNamespace;
inline int commitsBeforeFailure = -1;
inline int nextHandle = 1;
inline void reset() {
  records.clear();
  handles.clear();
  pending.clear();
  failCommitNamespace.clear();
  commitsBeforeFailure = -1;
  nextHandle = 1;
}
}  // namespace lcp_test_nvs
inline esp_err_t nvs_open(const char* ns, int mode, nvs_handle_t* out) {
  if (mode == NVS_READONLY && !lcp_test_nvs::records.count(ns)) return ESP_ERR_NVS_NOT_FOUND;
  *out = lcp_test_nvs::nextHandle++;
  lcp_test_nvs::handles[*out] = ns;
  return ESP_OK;
}
inline esp_err_t nvs_get_blob(nvs_handle_t handle, const char*, void* out, size_t* size) {
  const auto& ns = lcp_test_nvs::handles.at(handle);
  const auto it = lcp_test_nvs::records.find(ns);
  if (it == lcp_test_nvs::records.end()) return ESP_ERR_NVS_NOT_FOUND;
  if (*size < it->second.size()) return ESP_FAIL;
  *size = it->second.size();
  memcpy(out, it->second.data(), *size);
  return ESP_OK;
}
inline esp_err_t nvs_set_blob(nvs_handle_t handle, const char*, const void* data, size_t size) {
  const auto* first = static_cast<const uint8_t*>(data);
  lcp_test_nvs::pending[handle] = {first, first + size};
  return ESP_OK;
}
inline esp_err_t nvs_erase_key(nvs_handle_t handle, const char*) {
  if (!lcp_test_nvs::records.count(lcp_test_nvs::handles.at(handle))) return ESP_ERR_NVS_NOT_FOUND;
  lcp_test_nvs::pending[handle] = {};
  return ESP_OK;
}
inline esp_err_t nvs_commit(nvs_handle_t handle) {
  const auto& ns = lcp_test_nvs::handles.at(handle);
  if (ns == lcp_test_nvs::failCommitNamespace) {
    if (lcp_test_nvs::commitsBeforeFailure == 0) return ESP_FAIL;
    if (lcp_test_nvs::commitsBeforeFailure > 0) --lcp_test_nvs::commitsBeforeFailure;
  }
  const auto it = lcp_test_nvs::pending.find(handle);
  if (it != lcp_test_nvs::pending.end()) {
    if (it->second.empty())
      lcp_test_nvs::records.erase(ns);
    else
      lcp_test_nvs::records[ns] = it->second;
    lcp_test_nvs::pending.erase(it);
  }
  return ESP_OK;
}
inline void nvs_close(nvs_handle_t handle) {
  lcp_test_nvs::pending.erase(handle);
  lcp_test_nvs::handles.erase(handle);
}
