#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

// Inflated sizes of the archive's entries, by path.
inline std::map<std::string, uint32_t> zipEntrySizes;
inline bool zipCloseFails = false;
inline bool zipFindFails = false;

class ZipFile {
 public:
  class SizeIndex {};
  void enableSizeIndex(SizeIndex&, const std::string&) {}
  explicit ZipFile(const std::string&) {}
  bool open() { return true; }
  bool close() {
    if (!zipCloseFails) return true;
    zipCloseFails = false;
    return false;
  }
  bool getInflatedFileSize(const char* path, size_t* size) const {
    if (zipFindFails) {
      zipFindFails = false;
      return false;
    }
    const auto it = zipEntrySizes.find(path);
    if (it == zipEntrySizes.end()) return false;
    *size = it->second;
    return true;
  }
};
