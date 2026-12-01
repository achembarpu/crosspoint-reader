#pragma once

#include <cstdint>
#include <string>
#include <sys/stat.h>

// Host-only identity; the simulator's FAT-shaped 32-bit cluster value folds
// inode bits and can identify two different files as the same file.
struct SimulatorFileIdentity { uint64_t device = 0, inode = 0; };
inline bool readSimulatorFileIdentity(const std::string& path, SimulatorFileIdentity& identity, bool allowDirectory = false) {
  struct stat st{};
  if (stat(path.c_str(), &st) || (!S_ISREG(st.st_mode) && !(allowDirectory && S_ISDIR(st.st_mode)))) return false;
  identity = {static_cast<uint64_t>(st.st_dev), static_cast<uint64_t>(st.st_ino)};
  return true;
}
