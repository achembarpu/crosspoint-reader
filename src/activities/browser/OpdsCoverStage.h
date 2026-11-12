#pragma once

#include <HalStorage.h>

#include <string>

#include "network/BundleStaging.h"
#include "util/StoragePathUtils.h"

// Own a cover until the details screen closes, without reusing public files.
class OpdsCoverStage {
 public:
  explicit OpdsCoverStage(bool png) : staging(png ? ".png" : ".jpg") {}
  OpdsCoverStage(const OpdsCoverStage&) = delete;
  OpdsCoverStage& operator=(const OpdsCoverStage&) = delete;

  ~OpdsCoverStage() {
    HalStorage::ExclusiveStorage lock;
    // A failed download did not prove ownership of any destination left here.
    if (!published && !coverPath.empty() && !isPathDefinitelyAbsent(coverPath)) staging.preserve();
    staging.cleanup();
  }

  bool begin() {
    if (!staging.begin()) return false;
    coverPath = staging.next();
    return true;
  }

  const std::string& path() const { return coverPath; }
  void markPublished() { published = true; }

 private:
  BundleStaging staging;
  std::string coverPath;
  bool published = false;
};
