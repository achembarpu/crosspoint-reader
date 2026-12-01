#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
namespace fake {
inline std::vector<uint8_t> bytes;
inline bool progressAvailable = true, metadataAvailable = true;
inline int epubLoads = 0, xtcLoads = 0;
inline int spineCount = 2;
inline unsigned xtcPages = 10;
inline void reset() {
  bytes.clear();
  progressAvailable = metadataAvailable = true;
  epubLoads = xtcLoads = 0;
  spineCount = 2;
  xtcPages = 10;
}
}  // namespace fake
