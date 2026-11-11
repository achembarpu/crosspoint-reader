#pragma once
#include <cstring>
#include <iterator>
#include <string>
namespace FsHelpers {
inline bool hasReflowableBookExtension(const std::string& path) { return path.find(".epub") != path.npos; }
inline bool hasXtcExtension(const std::string& path) { return path.find(".xtc") != path.npos; }
}  // namespace FsHelpers
