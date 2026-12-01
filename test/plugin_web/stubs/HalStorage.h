#pragma once
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct FakeNode {
  bool directory;
  std::string contents;
};
inline std::map<std::string, FakeNode> fakeNodes;
class HalFile {
 public:
  HalFile() = default;
  explicit HalFile(const std::string& p) : path_(p), valid_(fakeNodes.count(p)) {}
  explicit operator bool() const { return valid_; }
  bool isDirectory() const { return valid_ && fakeNodes.at(path_).directory; }
  HalFile openNextFile() {
    const std::string prefix = path_ + "/";
    for (const auto& pair : fakeNodes) {
      if (pair.first.compare(0, prefix.size(), prefix) != 0) continue;
      const auto rest = pair.first.substr(prefix.size());
      if (rest.find('/') != std::string::npos || rest <= last_) continue;
      last_ = rest;
      return HalFile(pair.first);
    }
    return {};
  }
  size_t getName(char* out, size_t cap) const {
    const auto name = path_.substr(path_.find_last_of('/') + 1);
    if (name.size() >= cap) return 0;
    std::memcpy(out, name.c_str(), name.size() + 1);
    return name.size();
  }
  size_t fileSize64() const { return fakeNodes.at(path_).contents.size(); }
  int read(void* out, size_t count) {
    if (failRead || reads_++ >= failAfterReads) return 0;
    const auto& text = fakeNodes.at(path_).contents;
    size_t n = std::min(count, text.size() - pos_);
    std::memcpy(out, text.data() + pos_, n);
    pos_ += n;
    return static_cast<int>(n);
  }
  bool failRead = false;
  size_t failAfterReads = SIZE_MAX;

 private:
  std::string path_, last_;
  size_t pos_ = 0;
  size_t reads_ = 0;
  bool valid_ = false;
};
struct FakeStorage {
  HalFile open(const char* path) { return HalFile(path); }
  bool exists(const char* path) const { return fakeNodes.count(path) != 0; }
};
inline FakeStorage Storage;
