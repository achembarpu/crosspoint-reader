#pragma once
#include <string>

#include "FakeProgress.h"
class Xtc {
 public:
  Xtc(const std::string&, const char*) {}
  const std::string& getCachePath() const {
    static const std::string p = "/book";
    return p;
  }
  bool load() {
    ++fake::xtcLoads;
    return fake::metadataAvailable;
  }
  unsigned getPageCount() const { return fake::xtcPages; }
  int calculateProgress(unsigned page) const { return page * 100 / fake::xtcPages; }
};
