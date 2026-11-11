#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace HalFileTest {
inline bool failNextWrite = false;
inline bool failNextClose = false;
}  // namespace HalFileTest

constexpr int O_WRITE = 1;
constexpr int O_CREAT = 2;
constexpr int O_TRUNC = 4;

class HalFile {
 public:
  HalFile() = default;
  explicit HalFile(const char* path) { open(path, "wb"); }
  ~HalFile() { close(); }
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  bool open(const char* path, const char* mode) {
    close();
    file_ = std::fopen(path, mode);
    return file_ != nullptr;
  }
  int available() const { return file_ ? static_cast<int>(size() - position()) : 0; }
  int read() {
    if (!file_ || readBytesLeft_ == 0) return -1;
    const int result = std::fgetc(file_);
    if (result >= 0) --readBytesLeft_;
    return result;
  }
  size_t read(void* buffer, size_t count) {
    const size_t allowed = count < readBytesLeft_ ? count : readBytesLeft_;
    const size_t result = file_ ? std::fread(buffer, 1, allowed, file_) : 0;
    readBytesLeft_ -= result;
    return result;
  }
  size_t write(const void* buffer, size_t count) {
    if (HalFileTest::failNextWrite) {
      HalFileTest::failNextWrite = false;
      return 0;
    }
    const size_t allowed = count < writeBytesLeft_ ? count : writeBytesLeft_;
    const size_t written = file_ ? std::fwrite(buffer, 1, allowed, file_) : 0;
    writeBytesLeft_ -= written;
    return written;
  }
  size_t write(uint8_t byte) { return write(&byte, 1); }
  bool flush() { return file_ && std::fflush(file_) == 0; }
  bool seek(size_t pos) {
    if (!file_ || seeksLeft_ == 0) return false;
    --seeksLeft_;
    return std::fseek(file_, static_cast<long>(pos), SEEK_SET) == 0;
  }
  bool seek64(uint64_t pos) {
    lastSeek64_ = pos;
    if (fakeLargeFile_ && pos == remapFrom_) return seek(remapTo_);
    if (pos > SIZE_MAX) return false;
    return seek(static_cast<size_t>(pos));
  }
  bool seekCur(size_t offset) { return file_ && std::fseek(file_, static_cast<long>(offset), SEEK_CUR) == 0; }
  bool close() {
    if (!file_) return false;
    const bool ok = std::fclose(file_) == 0;
    file_ = nullptr;
    if (HalFileTest::failNextClose) {
      HalFileTest::failNextClose = false;
      return false;
    }
    return ok;
  }
  bool isOpen() const { return file_ != nullptr; }
  explicit operator bool() const { return isOpen(); }
  size_t position() const { return file_ ? static_cast<size_t>(std::ftell(file_)) : 0; }
  size_t size() const {
    if (!file_) return 0;
    if (fakeLargeFile_) return reportedSize32_;
    const long offset = std::ftell(file_);
    std::fseek(file_, 0, SEEK_END);
    const long end = std::ftell(file_);
    std::fseek(file_, offset, SEEK_SET);
    return end > 0 ? static_cast<size_t>(end) : 0;
  }
  uint64_t fileSize64() const { return fakeLargeFile_ ? virtualFileSize_ : size(); }

  size_t write(const uint8_t* buffer, size_t count) { return write(static_cast<const void*>(buffer), count); }
  void limitWritesTo(size_t count) { writeBytesLeft_ = count; }
  void limitReadsTo(size_t count) { readBytesLeft_ = count; }
  void limitSeeksTo(size_t count) { seeksLeft_ = count; }
  void fakeLargeFile(uint64_t actualSize, uint32_t size32, uint64_t remapFrom, size_t remapTo) {
    fakeLargeFile_ = true;
    virtualFileSize_ = actualSize;
    reportedSize32_ = size32;
    remapFrom_ = remapFrom;
    remapTo_ = remapTo;
  }
  uint64_t lastSeek64() const { return lastSeek64_; }

 private:
  std::FILE* file_ = nullptr;
  size_t writeBytesLeft_ = SIZE_MAX;
  size_t readBytesLeft_ = SIZE_MAX;
  size_t seeksLeft_ = SIZE_MAX;
  bool fakeLargeFile_ = false;
  uint64_t virtualFileSize_ = 0;
  uint32_t reportedSize32_ = 0;
  uint64_t remapFrom_ = 0;
  size_t remapTo_ = 0;
  uint64_t lastSeek64_ = 0;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }
  int readOpens = 0;
  std::string dictionaryTempPath;
  std::string resolvePath(const std::string& path) const {
    return path == "/.crosspoint/dicthtml.tmp" && !dictionaryTempPath.empty() ? dictionaryTempPath : path;
  }
  HalFile open(const char* path, int) { return HalFile(resolvePath(path).c_str()); }
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    readOpens++;
    return file.open(resolvePath(path).c_str(), "rb");
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) { return file.open(path.c_str(), "wb"); }
  bool exists(const char* path) const {
    std::FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    std::fclose(file);
    return true;
  }
  bool remove(const std::string& path) { return std::remove(resolvePath(path).c_str()) == 0; }
  bool rename(const char* from, const char* to) { return std::rename(from, to) == 0; }
};

#define Storage HalStorage::getInstance()

inline uint32_t millis() { return 0; }
inline void delay(uint32_t) {}
