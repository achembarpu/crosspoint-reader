#pragma once

#include <string>
#include <string_view>

namespace FsHelpers {
inline bool checkFileExtension(std::string_view path, const char* extension) { return path.ends_with(extension); }
inline bool hasEpubExtension(const std::string& path) { return checkFileExtension(path, ".epub"); }
inline bool hasReflowableBookExtension(std::string_view path) {
  return checkFileExtension(path, ".epub") || checkFileExtension(path, ".txt") || checkFileExtension(path, ".md") ||
         checkFileExtension(path, ".markdown");
}
inline bool hasXtcExtension(std::string_view path) {
  return checkFileExtension(path, ".xtc") || checkFileExtension(path, ".xtch");
}
}  // namespace FsHelpers
