#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

class Print {
 public:
  virtual ~Print() = default;
  virtual size_t write(uint8_t data) = 0;
  virtual size_t write(const uint8_t* data, size_t size) {
    size_t written = 0;
    while (written < size && write(data[written]) == 1) written++;
    return written;
  }
};

// In-memory read-only file. Records every read offset so tests can prove
// which regions of the archive a lookup touched.
class HalFile : public Print {
  friend class HalStorage;

 public:
  size_t size() { return data ? data->size() : 0; }
  size_t position() const { return pos; }
  int available() const { return data ? static_cast<int>(data->size() - pos) : 0; }
  bool seek(size_t offset) { return seekSet(offset); }
  bool seekSet(size_t offset) {
    ++seekCalls;
    if (failSeekCall == seekCalls) return false;
    if (!data || offset > data->size()) return false;
    pos = offset;
    return true;
  }
  bool seekCur(int64_t offset) {
    const int64_t target = static_cast<int64_t>(pos) + offset;
    if (target < 0) return false;
    return seekSet(static_cast<size_t>(target));
  }
  int read(void* dst, size_t len) {
    if (!data) return -1;
    ++readCalls;
    readOffsets.push_back(pos);
    if (failReadCall == readCalls || failReadOffset == pos) return -1;
    const size_t remaining = data->size() - pos;
    size_t count = len < remaining ? len : remaining;
    if ((shortReadOffset == pos || shortReadCall == readCalls) && count > 0) --count;
    readBytes += count;
    std::memcpy(dst, data->data() + pos, count);
    pos += count;
    return static_cast<int>(count);
  }
  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t* bytes, size_t count) override {
    if (!data || failNextWrite) {
      failNextWrite = false;
      return 0;
    }
    if (pos + count > data->size()) data->resize(pos + count);
    std::memcpy(data->data() + pos, bytes, count);
    pos += count;
    return count;
  }
  size_t write(const void* bytes, size_t count) { return write(static_cast<const uint8_t*>(bytes), count); }
  bool close() {
    data = nullptr;
    pos = 0;
    if (!failNextClose) return true;
    failNextClose = false;
    return false;
  }
  bool isOpen() const { return data != nullptr; }
  explicit operator bool() const { return isOpen(); }

  static inline std::vector<size_t> readOffsets;
  static inline size_t readCalls = 0;
  static inline size_t readBytes = 0;
  static inline size_t failReadCall = 0;
  static inline size_t seekCalls = 0;
  static inline size_t failSeekCall = 0;
  static inline bool failNextClose = false;
  static inline bool failNextWrite = false;
  static inline size_t failReadOffset = SIZE_MAX;
  static inline size_t shortReadOffset = SIZE_MAX;
  static inline size_t shortReadCall = 0;

 private:
  std::vector<uint8_t>* data = nullptr;
  size_t pos = 0;
};

constexpr int O_RDONLY = 0;
constexpr int O_RDWR = 1;
constexpr int O_CREAT = 2;
constexpr int O_EXCL = 4;
constexpr int O_TRUNC = 8;

class HalStorage {
 public:
  class ExclusiveStorage {};
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    openCount++;
    if (path == filePath)
      file.data = &fileData;
    else {
      const auto it = scratch.find(path);
      if (it == scratch.end()) return false;
      file.data = &it->second;
    }
    file.pos = 0;
    return true;
  }

  HalFile open(const char* path, int flags) {
    HalFile file;
    auto it = scratch.find(path);
    if ((flags & O_EXCL) && it != scratch.end()) return file;
    if (it == scratch.end() && (flags & O_CREAT)) it = scratch.emplace(path, std::vector<uint8_t>{}).first;
    if (it == scratch.end()) return file;
    if (flags & O_TRUNC) it->second.clear();
    file.data = &it->second;
    return file;
  }
  bool exists(const char* path) { return scratch.find(path) != scratch.end(); }
  bool remove(const char* path) { return scratch.erase(path) == 1; }

  void setFile(const std::string& path, std::vector<uint8_t> bytes) {
    filePath = path;
    fileData = std::move(bytes);
    openCount = 0;
    HalFile::readOffsets.clear();
    HalFile::readCalls = HalFile::failReadCall = 0;
    HalFile::readBytes = 0;
    HalFile::seekCalls = HalFile::failSeekCall = 0;
    HalFile::failNextClose = false;
    HalFile::failNextWrite = false;
    HalFile::failReadOffset = HalFile::shortReadOffset = SIZE_MAX;
    HalFile::shortReadCall = 0;
  }

  int openCount = 0;

 private:
  std::string filePath;
  std::vector<uint8_t> fileData;
  std::unordered_map<std::string, std::vector<uint8_t>> scratch;
};

#define Storage HalStorage::getInstance()
