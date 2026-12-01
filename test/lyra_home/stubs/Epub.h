#pragma once
#include <string>

#include "FakeProgress.h"
class Epub {
 public:
  Epub(const std::string&, const char*) {}
  const std::string& getCachePath() const {
    static const std::string p = "/book";
    return p;
  }
  bool load(bool build, bool skipCss) {
    ++fake::epubLoads;
    return !build && skipCss && fake::metadataAvailable;
  }
  int getSpineItemsCount() const { return fake::spineCount; }
  int getBookSize() const { return 100; }
  float calculateProgress(int spine, float fraction) const { return (spine + fraction) / fake::spineCount; }
};
