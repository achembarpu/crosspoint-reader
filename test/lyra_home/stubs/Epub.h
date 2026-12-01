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
  bool readCachedProgress(int spine, float fraction, int& percent) {
    ++fake::epubLoads;
    if (!fake::metadataAvailable || spine > fake::spineCount || fake::spineCount <= 0) return false;
    percent = spine == fake::spineCount ? 100 : static_cast<int>((spine + fraction) / fake::spineCount * 100 + 0.5f);
    return true;
  }
};
