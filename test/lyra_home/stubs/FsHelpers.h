#pragma once
#include <string>
namespace FsHelpers {
inline bool hasReflowableBookExtension(const std::string& p) {
  return p.ends_with(".epub") || p.ends_with(".txt") || p.ends_with(".md");
}
inline bool hasXtcExtension(const std::string& p) { return p.ends_with(".xtc"); }
}  // namespace FsHelpers
