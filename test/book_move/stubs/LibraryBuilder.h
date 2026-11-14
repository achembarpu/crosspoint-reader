#pragma once
namespace library {
inline bool isLibraryBookFile(const char*) { return true; }
inline bool markLibraryIndexDirty() { return true; }
}  // namespace library
