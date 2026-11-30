#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
namespace fake {
inline std::vector<uint8_t> bytes;
inline bool openOk = true;
inline int failedSeek = -1;
inline int failReadAfter = -1;
inline int maxRead = 1024;
inline int readCount = 0;
}
class HalFile {
  size_t position = 0;
 public:
  size_t fileSize() const { return fake::bytes.size(); }
  bool seekSet(size_t offset) {
    if (static_cast<int>(offset) == fake::failedSeek) return false;
    position = offset;
    return true;
  }
  int read(uint8_t* dest, size_t count) {
    if (fake::failReadAfter >= 0 && fake::readCount++ >= fake::failReadAfter) return -1;
    count = std::min({count, fake::bytes.size() - position, static_cast<size_t>(fake::maxRead)});
    std::memcpy(dest, fake::bytes.data() + position, count);
    position += count;
    return static_cast<int>(count);
  }
};
struct FakeStorage {
  bool openFileForRead(const char*, const std::string&, HalFile&) { return fake::openOk; }
};
inline FakeStorage Storage;
