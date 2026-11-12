#pragma once

#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace progressTest {
inline std::vector<uint8_t> bytes;
inline bool exists = false;
inline bool tempExists = false;
inline bool failOpen = false;
inline bool canProveAbsent = true;
inline bool canProveTempAbsent = true;
inline std::vector<uint8_t> tempBytes;
inline int readLimit = -1;
inline int writeLimit = -1;
inline bool failClose = false;
inline bool failRename = false;
inline bool failRemove = false;
}  // namespace progressTest

class HalFile {
 public:
  explicit HalFile(bool opened = false) : opened(opened) {}
  explicit operator bool() const { return opened; }
  size_t size() { return progressTest::bytes.size(); }
  int read(void* output, size_t count) {
    if (progressTest::readLimit == -2) return -1;
    if (progressTest::readLimit >= 0) count = std::min(count, static_cast<size_t>(progressTest::readLimit));
    std::memcpy(output, progressTest::bytes.data(), count);
    return static_cast<int>(count);
  }
  bool close() { return !progressTest::failClose; }
  size_t write(const uint8_t* data, size_t count) {
    if (progressTest::writeLimit >= 0) count = std::min(count, static_cast<size_t>(progressTest::writeLimit));
    progressTest::tempBytes.assign(data, data + count);
    return count;
  }
  void flush() {}

 private:
  bool opened;
};

class HalStorage {
 public:
  class ExclusiveStorage {
   public:
    ~ExclusiveStorage() {}
  };
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }
  bool openFileForRead(const char*, const std::string&, HalFile& file) {
    const bool opened = progressTest::exists && !progressTest::failOpen;
    file = HalFile(opened);
    return opened;
  }
  bool isPathDefinitelyAbsent(const std::string& path) {
    if (path.ends_with(".tmp")) return !progressTest::tempExists && progressTest::canProveTempAbsent;
    return !progressTest::exists && progressTest::canProveAbsent;
  }
  HalFile open(const char*, int flags) {
    if (flags != (O_WRONLY | O_CREAT | O_EXCL) || progressTest::tempExists) return HalFile(false);
    progressTest::tempExists = true;
    progressTest::tempBytes.clear();
    return HalFile(true);
  }
  bool remove(const char*) {
    if (progressTest::failRemove) return false;
    if (!progressTest::exists) return false;
    progressTest::exists = false;
    progressTest::bytes.clear();
    return true;
  }
  bool rename(const char*, const char*) {
    if (progressTest::failRename || !progressTest::tempExists || progressTest::exists) return false;
    progressTest::bytes = progressTest::tempBytes;
    progressTest::exists = true;
    progressTest::tempExists = false;
    progressTest::tempBytes.clear();
    return true;
  }
};
#define Storage HalStorage::getInstance()
