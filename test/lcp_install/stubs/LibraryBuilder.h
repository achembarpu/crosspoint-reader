#pragma once
#include <string>
namespace library {
inline bool isLibraryBookFile(const std::string&) { return true; }
inline bool markLibraryIndexDirty() { return true; }
}  // namespace library
