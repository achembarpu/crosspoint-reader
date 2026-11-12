#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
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
    if (shortReadOffset == pos && count > 0) --count;
    std::memcpy(dst, data->data() + pos, count);
    pos += count;
    return static_cast<int>(count);
  }
  size_t write(uint8_t) override { return 0; }
  size_t write(const uint8_t*, size_t) override { return 0; }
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
  static inline size_t failReadCall = 0;
  static inline size_t seekCalls = 0;
  static inline size_t failSeekCall = 0;
  static inline bool failNextClose = false;
  static inline size_t failReadOffset = SIZE_MAX;
  static inline size_t shortReadOffset = SIZE_MAX;

 private:
  const std::vector<uint8_t>* data = nullptr;
  size_t pos = 0;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    openCount++;
    if (path != filePath) return false;
    file.data = &fileData;
    file.pos = 0;
    return true;
  }

  void setFile(const std::string& path, std::vector<uint8_t> bytes) {
    filePath = path;
    fileData = std::move(bytes);
    openCount = 0;
    HalFile::readOffsets.clear();
    HalFile::readCalls = HalFile::failReadCall = 0;
    HalFile::seekCalls = HalFile::failSeekCall = 0;
    HalFile::failNextClose = false;
    HalFile::failReadOffset = HalFile::shortReadOffset = SIZE_MAX;
  }

  int openCount = 0;

 private:
  std::string filePath;
  std::vector<uint8_t> fileData;
};

#define Storage HalStorage::getInstance()
