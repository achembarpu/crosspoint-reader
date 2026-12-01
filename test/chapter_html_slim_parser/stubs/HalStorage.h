#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

namespace HalFileTest {
inline bool failNextWrite = false;
inline size_t maxNextWrite = SIZE_MAX;
inline int writesBeforeFailure = -1;
inline int writesBeforeShort = -1;
inline bool failNextClose = false;
inline bool failNextRename = false;
inline bool failNextSeek = false;
inline int seeksBeforeFailure = -1;
inline size_t seekCalls = 0;
inline bool failNextRead = false;
inline int readsBeforeFailure = -1;
inline int readsBeforeError = -1;
inline int sizesBeforeZero = -1;
inline bool failNextOpen = false;
inline int opensBeforeFailure = -1;
inline bool failAbsenceChecks = false;
inline bool failNextReplaceAfterRemove = false;
inline void (*onReplaceFile)() = nullptr;
inline size_t readCalls = 0;
inline size_t readBytes = 0;
inline size_t writeCalls = 0;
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
  int read(void* buffer, size_t count) {
    ++HalFileTest::readCalls;
    if (HalFileTest::readsBeforeError == 0) {
      HalFileTest::readsBeforeError = -1;
      return -1;
    }
    if (HalFileTest::readsBeforeError > 0) --HalFileTest::readsBeforeError;
    if (HalFileTest::failNextRead || HalFileTest::readsBeforeFailure == 0) {
      HalFileTest::failNextRead = false;
      HalFileTest::readsBeforeFailure = -1;
      return 0;
    }
    if (HalFileTest::readsBeforeFailure > 0) --HalFileTest::readsBeforeFailure;
    const size_t allowed = count < readBytesLeft_ ? count : readBytesLeft_;
    const size_t result = file_ ? std::fread(buffer, 1, allowed, file_) : 0;
    HalFileTest::readBytes += result;
    readBytesLeft_ -= result;
    return static_cast<int>(result);
  }
  size_t write(const void* buffer, size_t count) {
    ++HalFileTest::writeCalls;
    if (HalFileTest::failNextWrite || HalFileTest::writesBeforeFailure == 0) {
      HalFileTest::failNextWrite = false;
      HalFileTest::writesBeforeFailure = -1;
      return 0;
    }
    if (HalFileTest::writesBeforeFailure > 0) --HalFileTest::writesBeforeFailure;
    if (HalFileTest::writesBeforeShort == 0) {
      HalFileTest::writesBeforeShort = -1;
      return file_ && count ? std::fwrite(buffer, 1, count - 1, file_) : 0;
    }
    if (HalFileTest::writesBeforeShort > 0) --HalFileTest::writesBeforeShort;
    const size_t capped = count < HalFileTest::maxNextWrite ? count : HalFileTest::maxNextWrite;
    HalFileTest::maxNextWrite = SIZE_MAX;
    const size_t allowed = capped < writeBytesLeft_ ? capped : writeBytesLeft_;
    const size_t written = file_ ? std::fwrite(buffer, 1, allowed, file_) : 0;
    writeBytesLeft_ -= written;
    return written;
  }
  size_t write(uint8_t byte) { return write(&byte, 1); }
  bool flush() { return file_ && std::fflush(file_) == 0; }
  bool seek(size_t pos) {
    ++HalFileTest::seekCalls;
    if (HalFileTest::failNextSeek || HalFileTest::seeksBeforeFailure == 0) {
      HalFileTest::failNextSeek = false;
      HalFileTest::seeksBeforeFailure = -1;
      return false;
    }
    if (HalFileTest::seeksBeforeFailure > 0) --HalFileTest::seeksBeforeFailure;
    return file_ && std::fseek(file_, static_cast<long>(pos), SEEK_SET) == 0;
  }
  bool seek64(uint64_t pos) {
    if (pos > SIZE_MAX) return false;
    return seek(static_cast<size_t>(pos));
  }
  bool seekCur(size_t offset) { return file_ && std::fseek(file_, static_cast<long>(offset), SEEK_CUR) == 0; }
  bool sync() { return file_ && std::fflush(file_) == 0; }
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
    if (HalFileTest::sizesBeforeZero == 0) {
      HalFileTest::sizesBeforeZero = -1;
      return 0;
    }
    if (HalFileTest::sizesBeforeZero > 0) --HalFileTest::sizesBeforeZero;
    const long offset = std::ftell(file_);
    std::fseek(file_, 0, SEEK_END);
    const long end = std::ftell(file_);
    std::fseek(file_, offset, SEEK_SET);
    return end > 0 ? static_cast<size_t>(end) : 0;
  }
  uint64_t fileSize64() const { return size(); }

  size_t write(const uint8_t* buffer, size_t count) { return write(static_cast<const void*>(buffer), count); }
  void limitWritesTo(size_t count) { writeBytesLeft_ = count; }
  void limitReadsTo(size_t count) { readBytesLeft_ = count; }

 private:
  std::FILE* file_ = nullptr;
  size_t writeBytesLeft_ = SIZE_MAX;
  size_t readBytesLeft_ = SIZE_MAX;
};

class HalStorage {
 public:
  struct ExclusiveStorage {};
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
    if (HalFileTest::failNextOpen || HalFileTest::opensBeforeFailure == 0) {
      HalFileTest::failNextOpen = false;
      HalFileTest::opensBeforeFailure = -1;
      return false;
    }
    if (HalFileTest::opensBeforeFailure > 0) --HalFileTest::opensBeforeFailure;
    return file.open(resolvePath(path).c_str(), "rb");
  }
  bool isPathDefinitelyAbsent(const std::string& path) {
    if (HalFileTest::failAbsenceChecks) return false;
    std::error_code error;
    const std::filesystem::path p(path);
    if (!std::filesystem::is_directory(p.parent_path(), error) || error) return false;
    const bool exists = std::filesystem::exists(p, error);
    return !error && !exists;
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) { return file.open(path.c_str(), "wb"); }
  bool exists(const char* path) const {
    std::FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    std::fclose(file);
    return true;
  }
  bool remove(const std::string& path) { return std::remove(resolvePath(path).c_str()) == 0; }
  bool removeDir(const char* path) {
    std::error_code error;
    std::filesystem::remove_all(path, error);
    return !error;
  }
  bool rename(const char* from, const char* to) {
    if (HalFileTest::failNextRename) {
      HalFileTest::failNextRename = false;
      return false;
    }
    return std::rename(from, to) == 0;
  }
  bool replaceFile(const char* from, const char* to) {
    if (HalFileTest::onReplaceFile) HalFileTest::onReplaceFile();
    if (HalFileTest::failNextReplaceAfterRemove) {
      HalFileTest::failNextReplaceAfterRemove = false;
      std::remove(to);
      return false;
    }
    return std::rename(from, to) == 0;
  }
};

#define Storage HalStorage::getInstance()

inline uint32_t millis() { return 0; }
inline void delay(uint32_t) {}
