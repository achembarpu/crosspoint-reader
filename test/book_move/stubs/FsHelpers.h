#pragma once
#include <string>
namespace FsHelpers {
inline bool hasReflowableBookExtension(const std::string& p) {
  return p.size() >= 5 && p.substr(p.size() - 5) == ".epub";
}
inline bool hasXtcExtension(const std::string& p) { return p.size() >= 4 && p.substr(p.size() - 4) == ".xtc"; }
}  // namespace FsHelpers
