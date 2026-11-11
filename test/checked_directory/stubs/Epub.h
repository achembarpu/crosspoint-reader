#pragma once
#include <string>
class Epub {
 public:
  Epub(const std::string&, const std::string&) {}
  bool clearCache() { return true; }
  const std::string& getCachePath() const {
    static const std::string root = "/.crosspoint/epub_123";
    return root;
  }
};
