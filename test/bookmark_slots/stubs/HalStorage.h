#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace BookmarkSlotTest {
inline int writesBeforeFailure = -1;
inline int shortWriteAfter = -1;
inline bool failNextSync = false;
inline int syncsBeforeFailure = -1;
inline std::string legacyRoot;
}
class HalFile {
 public:
  HalFile() = default;
  explicit HalFile(std::FILE* file) : file_(file) {}
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;
  HalFile(HalFile&& other) noexcept : file_(std::exchange(other.file_, nullptr)) {}
  HalFile& operator=(HalFile&& other) noexcept {
    if (this != &other) { close(); file_ = std::exchange(other.file_, nullptr); }
    return *this;
  }
  ~HalFile() { if (file_) close(); }
  explicit operator bool() const { return file_ != nullptr; }
  bool isDirectory() const { struct stat st{}; return !file_ || fstat(fileno(file_), &st) || S_ISDIR(st.st_mode); }
  size_t size() const { struct stat st{}; return file_ && !fstat(fileno(file_), &st) ? st.st_size : 0; }
  size_t position() const { return file_ ? static_cast<size_t>(std::ftell(file_)) : 0; }
  uint32_t firstCluster() const { struct stat st{}; return file_ && !fstat(fileno(file_), &st) ? static_cast<uint32_t>(st.st_ino) : 0; }
  int read(void* data, size_t count) { return file_ ? static_cast<int>(std::fread(data, 1, count, file_)) : -1; }
  size_t write(const void* data, size_t count) {
    if (BookmarkSlotTest::shortWriteAfter == 0) {
      BookmarkSlotTest::shortWriteAfter = -1;
      return file_ ? std::fwrite(data, 1, count / 2, file_) : 0;
    }
    if (BookmarkSlotTest::shortWriteAfter > 0) --BookmarkSlotTest::shortWriteAfter;
    if (BookmarkSlotTest::writesBeforeFailure == 0) { BookmarkSlotTest::writesBeforeFailure = -1; return 0; }
    if (BookmarkSlotTest::writesBeforeFailure > 0) --BookmarkSlotTest::writesBeforeFailure;
    return file_ ? std::fwrite(data, 1, count, file_) : 0;
  }
  bool seek(size_t pos) { return file_ && std::fseek(file_, static_cast<long>(pos), SEEK_SET) == 0; }
  bool sync() {
    if (BookmarkSlotTest::failNextSync || BookmarkSlotTest::syncsBeforeFailure == 0) {
      BookmarkSlotTest::failNextSync = false;
      BookmarkSlotTest::syncsBeforeFailure = -1;
      return false;
    }
    if (BookmarkSlotTest::syncsBeforeFailure > 0) --BookmarkSlotTest::syncsBeforeFailure;
    return file_ && std::fflush(file_) == 0;
  }
  bool close() { if (!file_) return false; bool ok = std::fclose(file_) == 0; file_ = nullptr; return ok; }
 private:
  std::FILE* file_ = nullptr;
};
inline std::string bookmarkTestPath(const std::string& path) {
  constexpr const char* prefix = "/.crosspoint/bookmarks";
  if (!BookmarkSlotTest::legacyRoot.empty() && path.compare(0, std::strlen(prefix), prefix) == 0)
    return BookmarkSlotTest::legacyRoot + path.substr(std::strlen(prefix));
  return path;
}
class HalStorage {
 public:
  class ExclusiveStorage {};
  static HalStorage& getInstance() { static HalStorage storage; return storage; }
  HalFile open(const char* path, int flags) {
    const auto mapped = bookmarkTestPath(path);
    const int fd = ::open(mapped.c_str(), flags, 0600);
    if (fd < 0) return HalFile();
    std::FILE* stream = fdopen(fd, (flags & O_RDWR) ? "r+b" : "rb");
    if (!stream) { ::close(fd); return HalFile(); }
    return HalFile(stream);
  }
  bool isPathDefinitelyAbsent(const std::string& path) const {
    std::error_code error;
    auto p = std::filesystem::path(bookmarkTestPath(path));
    if (path == "/.crosspoint/bookmarks" && BookmarkSlotTest::legacyRoot.empty() &&
        !std::filesystem::exists("/.crosspoint")) return true;
    if (!std::filesystem::is_directory(p.parent_path(), error) || error) return false;
    return !std::filesystem::exists(p, error) && !error;
  }
  bool remove(const char* path) { return std::remove(bookmarkTestPath(path).c_str()) == 0; }
};
#define Storage HalStorage::getInstance()
