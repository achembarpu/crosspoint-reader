#pragma once

#include <fcntl.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <vector>

struct PowerCut {};
struct ProgressStorage;

class HalFile {
 public:
  explicit operator bool() const { return opened; }
  bool isDirectory() const { return false; }
  size_t size() const { return bytes.size(); }
  int read(void* data, size_t count);
  size_t write(const void* data, size_t count);
  bool close();

  std::string path;
  std::vector<uint8_t> bytes;
  bool opened = false;
  bool writable = false;
};

struct ProgressStorage {
  enum class CloseFault { None, BeforeCommit, AfterCommit, ReportFailure };
  std::map<std::string, std::vector<uint8_t>> disk;
  std::string failedRead, failedOpen;
  int interruptedWrite = -1;
  int shortWrite = -1;
  CloseFault closeFault = CloseFault::None;
  bool failedScan = false;
  unsigned opens = 0, writes = 0, scans = 0;

  bool exists(const char* path) const { return disk.contains(path); }

  HalFile open(const char* path, int flags = O_RDONLY) {
    ++opens;
    if (failedOpen == path) return {};
    if ((flags & O_EXCL) && disk.contains(path)) return {};
    if (!disk.contains(path)) {
      if (!(flags & O_CREAT)) return {};
      disk[path] = {};
    }
    return {path, disk.at(path), true, (flags & O_ACCMODE) != O_RDONLY};
  }

  bool bookCacheFilesAbsent(const char* parent, std::span<const char* const> names) {
    ++scans;
    if (failedScan) return false;
    for (const char* name : names) {
      if (disk.contains(std::string(parent) + "/" + name)) return false;
    }
    return true;
  }
};

struct HalStorage {
  struct StorageLock {
    ~StorageLock() {}  // RAII in firmware
  };
};
inline ProgressStorage Storage;

inline int HalFile::read(void* data, size_t count) {
  assert(opened);
  if (Storage.failedRead == path) return 0;
  count = std::min(bytes.size(), count);
  if (count) std::memcpy(data, bytes.data(), count);
  return static_cast<int>(count);
}

inline size_t HalFile::write(const void* data, size_t count) {
  assert(opened && writable);
  ++Storage.writes;
  const bool interrupted = Storage.interruptedWrite >= 0;
  if (interrupted) count = std::min(count, static_cast<size_t>(Storage.interruptedWrite));
  if (Storage.shortWrite >= 0) count = std::min(count, static_cast<size_t>(Storage.shortWrite));
  bytes.resize(std::max(bytes.size(), count));
  if (count) std::memcpy(bytes.data(), data, count);
  if (interrupted) {
    Storage.disk[path] = bytes;
    throw PowerCut{};
  }
  return count;
}

inline bool HalFile::close() {
  assert(opened);
  opened = false;
  if (!writable) return true;
  if (Storage.closeFault == ProgressStorage::CloseFault::BeforeCommit) throw PowerCut{};
  if (Storage.closeFault == ProgressStorage::CloseFault::ReportFailure) return false;
  Storage.disk[path] = bytes;
  if (Storage.closeFault == ProgressStorage::CloseFault::AfterCommit) throw PowerCut{};
  return true;
}
