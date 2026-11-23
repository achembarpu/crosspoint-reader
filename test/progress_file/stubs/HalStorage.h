#pragma once

#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace progressTest {
inline std::vector<uint8_t> bytes;
inline bool exists = false;
inline bool tempExists = false;
inline bool failOpen = false;
inline bool canProveAbsent = true;
inline bool canProveTempAbsent = true;
inline std::vector<uint8_t> tempBytes;
inline std::vector<uint8_t> slotBytes[2];
inline bool slotExists[2]{};
inline int inaccessibleSlot = -1;
inline int writableSlot(std::string_view path) {
  if (path.ends_with("/progress.0")) return 0;
  if (path.ends_with("/progress.1")) return 1;
  return -1;
}
inline bool backupExists = false;
inline std::vector<uint8_t> backupBytes;
inline int readLimit = -1;
inline int writeLimit = -1;
inline bool failClose = false;
inline bool failRemove = false;
}  // namespace progressTest

class HalFile {
 public:
  explicit HalFile(bool opened = false, bool backup = false, int slot = -1) : slot(slot), opened(opened), backup(backup) {}
  explicit operator bool() const { return opened; }
  bool isDirectory() const { return false; }
  size_t size() { return bytes().size(); }
  int read(void* output, size_t count) {
    if (progressTest::readLimit == -2) return -1;
    if (progressTest::readLimit >= 0) count = std::min(count, static_cast<size_t>(progressTest::readLimit));
    count = std::min(count, bytes().size());
    if (count) std::memcpy(output, bytes().data(), count);
    return static_cast<int>(count);
  }
  bool close() { return !progressTest::failClose; }
  size_t write(const uint8_t* data, size_t count) {
    if (progressTest::writeLimit >= 0) count = std::min(count, static_cast<size_t>(progressTest::writeLimit));
    auto& target = bytes();
    if (target.size() < count) target.resize(count);
    if (count) std::memcpy(target.data(), data, count);
    return count;
  }
  void flush() {}

 private:
  std::vector<uint8_t>& bytes() {
    if (slot >= 0) return progressTest::slotBytes[slot];
    return backup ? progressTest::backupBytes : progressTest::bytes;
  }
  int slot;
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
    const int slot = progressTest::writableSlot(path);
    if (slot >= 0) return !progressTest::slotExists[slot] && slot != progressTest::inaccessibleSlot;
    if (path.find("/progress.legacy.") != std::string::npos) return !progressTest::backupExists;
    if (path.ends_with(".tmp")) return !progressTest::tempExists && progressTest::canProveTempAbsent;
    return !progressTest::exists && progressTest::canProveAbsent;
  }
  HalFile open(const char* path, int flags = O_RDONLY) {
    const int slot = progressTest::writableSlot(path);
    if (slot >= 0) {
      if (slot == progressTest::inaccessibleSlot) return HalFile{};
      if ((flags & O_EXCL) && progressTest::slotExists[slot]) return HalFile{};
      if (flags & O_CREAT) progressTest::slotExists[slot] = true;
      return HalFile(progressTest::slotExists[slot], false, slot);
    }
    if (flags == O_RDONLY) {
      HalFile file;
      openFileForRead("", path, file);
      return file;
    }
    if (std::strstr(path, "/progress.legacy.")) {
      if (flags != (O_WRONLY | O_CREAT | O_EXCL) || progressTest::backupExists) return HalFile(false);
      progressTest::backupExists = true;
      progressTest::backupBytes.clear();
      return HalFile(true, true);
    }
    return HalFile{};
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

};
#define Storage HalStorage::getInstance()
