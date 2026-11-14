#pragma once

#include <HalStorage.h>

#include <string>

#include "util/StoragePathUtils.h"

// Each attempt owns a fresh directory. Interrupted attempts are left intact
// and cannot block a retry or cause an unrelated .new file to be deleted.
class BundleStaging {
 public:
  BundleStaging() = default;
  BundleStaging(const BundleStaging&) = delete;
  BundleStaging& operator=(const BundleStaging&) = delete;

  ~BundleStaging() {
    if (directory.empty()) return;
    for (size_t i = 0; i < count; ++i) Storage.remove(path(i).c_str());
    Storage.rmdir(directory.c_str());
  }

  bool begin() {
    if (!directory.empty()) return false;
    for (unsigned i = 0; i < 65536; ++i) {
      const std::string candidate = "/.crosspoint/.bundle-stage-" + std::to_string(i);
      if (Storage.exists(candidate.c_str())) continue;
      if (!isPathDefinitelyAbsent(candidate)) return false;
      if (!Storage.mkdir(candidate.c_str())) return false;
      directory = candidate;
      return true;
    }
    return false;
  }

  std::string next() { return path(count++); }
  std::string path(size_t index) const { return directory + "/" + std::to_string(index); }

 private:
  std::string directory;
  size_t count = 0;
};
