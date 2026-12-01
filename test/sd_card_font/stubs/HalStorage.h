#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

inline std::vector<uint8_t> sdFontTestFile;
inline std::map<std::string, std::vector<uint8_t>> sdFontTestFiles;
inline size_t sdFontTestReads = 0;
inline bool sdFontFailNextRead = false;
inline void (*sdFontReadHook)() = nullptr;

struct SdFontTestEsp {
  size_t largestBlock = 200 * 1024;
  size_t getFreeHeap() const { return 200 * 1024; }
  size_t getMaxAllocHeap() const { return largestBlock; }
};
inline SdFontTestEsp ESP;
inline uint32_t millis() { return 0; }

class HalFile {
 public:
  bool seekSet(size_t position) {
    position_ = position;
    return opened_ && position <= bytes_->size();
  }
  int read(void* output, size_t count) {
    if (sdFontReadHook) sdFontReadHook();
    if (sdFontFailNextRead) {
      sdFontFailNextRead = false;
      return 0;
    }
    if (!opened_ || position_ > bytes_->size()) return 0;
    count = std::min(count, bytes_->size() - position_);
    std::memcpy(output, bytes_->data() + position_, count);
    position_ += count;
    sdFontTestReads++;
    return static_cast<int>(count);
  }
  void close() { opened_ = false; }
  size_t fileSize() const { return bytes_->size(); }
  void open(std::vector<uint8_t>* bytes = &sdFontTestFile) {
    bytes_ = bytes;
    opened_ = true;
    position_ = 0;
  }

 private:
  size_t position_ = 0;
  bool opened_ = false;
  std::vector<uint8_t>* bytes_ = &sdFontTestFile;
};

class HalStorage {
 public:
  class ExclusiveStorage {};
  bool openFileForRead(const char*, const char* path, HalFile& file) {
    if (sdFontTestFiles.empty()) {
      file.open();
      return true;
    }
    auto found = sdFontTestFiles.find(path);
    if (found == sdFontTestFiles.end()) return false;
    file.open(&found->second);
    return true;
  }
};
inline HalStorage Storage;
