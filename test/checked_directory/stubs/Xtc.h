#pragma once
#include <string>
class Xtc {
 public:
  Xtc(const std::string&, const std::string&) {}
  bool clearCache() { return true; }
  const std::string& getCachePath() const {
    static const std::string root = "/.crosspoint/xtc_123";
    return root;
  }
};
