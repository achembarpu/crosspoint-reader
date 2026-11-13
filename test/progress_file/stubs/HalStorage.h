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
inline bool backupExists = false;
inline std::vector<uint8_t> backupBytes;
inline int readLimit = -1;
inline int writeLimit = -1;
inline bool failClose = false;
inline bool failRename = false;
inline bool failRemove = false;
}  // namespace progressTest

class HalFile {
 public:
  explicit HalFile(bool opened = false, bool backup = false) : opened(opened), backup(backup) {}
  explicit operator bool() const { return opened; }
  size_t size() { return backup ? progressTest::backupBytes.size() : progressTest::bytes.size(); }
  int read(void* output, size_t count) {
    if (progressTest::readLimit == -2) return -1;
    if (progressTest::readLimit >= 0) count = std::min(count, static_cast<size_t>(progressTest::readLimit));
    const auto& bytes = backup ? progressTest::backupBytes : progressTest::bytes;
    count = std::min(count, bytes.size());
    std::memcpy(output, bytes.data(), count);
    return static_cast<int>(count);
  }
  bool close() { return !progressTest::failClose; }
  size_t write(const uint8_t* data, size_t count) {
    if (progressTest::writeLimit >= 0) count = std::min(count, static_cast<size_t>(progressTest::writeLimit));
    auto& bytes = backup ? progressTest::backupBytes : progressTest::tempBytes;
    bytes.assign(data, data + count);
    return count;
  }
  void flush() {}

 private:
  bool opened;
  bool backup;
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
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    const bool backup = path.find("/progress.legacy.") != std::string::npos;
    const bool opened = (backup ? progressTest::backupExists : progressTest::exists) && !progressTest::failOpen;
    file = HalFile(opened, backup);
    return opened;
  }
  bool isPathDefinitelyAbsent(const std::string& path) {
    if (path.find("/progress.legacy.") != std::string::npos) return !progressTest::backupExists;
    if (path.ends_with(".tmp")) return !progressTest::tempExists && progressTest::canProveTempAbsent;
    return !progressTest::exists && progressTest::canProveAbsent;
  }
  HalFile open(const char* path, int flags) {
    if (std::strstr(path, "/progress.legacy.")) {
      if (flags != (O_WRONLY | O_CREAT | O_EXCL) || progressTest::backupExists) return HalFile(false);
      progressTest::backupExists = true;
      progressTest::backupBytes.clear();
      return HalFile(true, true);
    }
    if (flags != (O_WRONLY | O_CREAT | O_EXCL) || progressTest::tempExists) return HalFile(false);
    progressTest::tempExists = true;
    progressTest::tempBytes.clear();
    return HalFile(true);
  }
  bool remove(const char* path) {
    if (progressTest::failRemove) return false;
    if (std::strstr(path, "/progress.legacy.")) {
      if (!progressTest::backupExists) return false;
      progressTest::backupExists = false;
      progressTest::backupBytes.clear();
      return true;
    }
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
