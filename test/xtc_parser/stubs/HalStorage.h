#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace fake_xtc {
inline std::vector<uint8_t> bytes;
inline int readsUntilFailure = -1;
inline bool failSeek = false;
inline bool failSpecificSeek = false;
inline uint64_t failedSeekOffset = 0;
inline bool shortRead = false;
inline uint64_t shortReadOffset = 0;
}  // namespace fake_xtc

class HalFile {
 public:
  bool isOpen() const { return open_; }
  void close() { open_ = false; }
  uint64_t fileSize64() const { return fake_xtc::bytes.size(); }
  bool seek(uint64_t offset) { return seek64(offset); }
  bool seek64(uint64_t offset) {
    if (fake_xtc::failSeek || (fake_xtc::failSpecificSeek && offset == fake_xtc::failedSeekOffset) ||
        offset > fake_xtc::bytes.size())
      return false;
    pos_ = static_cast<size_t>(offset);
    return true;
  }
  int read(void* dest, size_t count) {
    if (!open_ || fake_xtc::readsUntilFailure == 0) return -1;
    if (fake_xtc::shortRead && pos_ == fake_xtc::shortReadOffset) count = std::min(count, size_t{2});
    if (fake_xtc::readsUntilFailure > 0) --fake_xtc::readsUntilFailure;
    count = std::min(count, fake_xtc::bytes.size() - pos_);
    std::memcpy(dest, fake_xtc::bytes.data() + pos_, count);
    pos_ += count;
    return static_cast<int>(count);
  }
  void open() {
    open_ = true;
    pos_ = 0;
  }

 private:
  bool open_ = false;
  size_t pos_ = 0;
};

class HalStorage {
 public:
  void setFile(const char*, std::vector<uint8_t> bytes) {
    fake_xtc::bytes = std::move(bytes);
    fake_xtc::readsUntilFailure = -1;
    fake_xtc::failSeek = false;
  }
  bool openFileForRead(const char*, const char*, HalFile& file) {
    file.open();
    return true;
  }
};
inline HalStorage Storage;
