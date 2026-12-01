#pragma once

#include <cstdint>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>

class HalFile {
 public:
  HalFile() = default;
  ~HalFile() { close(); }

  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;
  HalFile(HalFile&& other) noexcept : file_(std::exchange(other.file_, nullptr)) {}
  HalFile& operator=(HalFile&& other) noexcept {
    if (this != &other) { close(); file_ = std::exchange(other.file_, nullptr); }
    return *this;
  }
  bool openExclusive(const char* path) {
    close();
    const int fd = ::open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    file_ = fdopen(fd, "r+b");
    if (!file_) { ::close(fd); return false; }
    return true;
  }
  bool isDirectory() const { struct stat st{}; return !file_ || fstat(fileno(file_), &st) || S_ISDIR(st.st_mode); }
  inline static uint32_t fakeEmptyCluster = 0;
  uint32_t firstCluster() const {
    struct stat st{};
    if (!file_ || fstat(fileno(file_), &st)) return 0;
    return st.st_size == 0 && fakeEmptyCluster ? fakeEmptyCluster : static_cast<uint32_t>(st.st_ino);
  }

  bool open(const char* path, const char* mode) {
    close();
    file_ = std::fopen(path, mode);
    return file_ != nullptr;
  }

  inline static bool failNextRead = false;
  size_t position() const { return file_ ? static_cast<size_t>(std::ftell(file_)) : 0; }

  size_t size() const { return position() + static_cast<size_t>(available()); }

  int available() const {
    if (!file_) return 0;
    const long position = std::ftell(file_);
    if (position < 0 || std::fseek(file_, 0, SEEK_END) != 0) return 0;
    const long end = std::ftell(file_);
    std::fseek(file_, position, SEEK_SET);
    return end >= position ? static_cast<int>(end - position) : 0;
  }

  int read(void* buffer, size_t count) {
    if (!file_) return -1;
    if (failNextRead) {
      failNextRead = false;
      return -1;
    }
    return static_cast<int>(std::fread(buffer, 1, count, file_));
  }

  inline static int writesBeforeFailure = -1;
  inline static int writesBeforeShort = -1;
  size_t write(const void* buffer, size_t count) {
    if (writesBeforeFailure == 0) { writesBeforeFailure = -1; return 0; }
    if (writesBeforeFailure > 0) --writesBeforeFailure;
    if (writesBeforeShort == 0) { writesBeforeShort = -1; return file_ && count ? std::fwrite(buffer, 1, count - 1, file_) : 0; }
    if (writesBeforeShort > 0) --writesBeforeShort;
    return file_ ? std::fwrite(buffer, 1, count, file_) : 0;
  }

  size_t write(uint8_t byte) { return write(&byte, 1); }

  bool seek(size_t pos) { return file_ && std::fseek(file_, static_cast<long>(pos), SEEK_SET) == 0; }

  bool seekCur(size_t count) { return file_ && std::fseek(file_, static_cast<long>(count), SEEK_CUR) == 0; }

  inline static bool failNextSync = false;
  inline static int syncsBeforeFailure = -1;

  bool sync() {
    if (failNextSync || syncsBeforeFailure == 0) {
      failNextSync = false;
      syncsBeforeFailure = -1;
      return false;
    }
    if (syncsBeforeFailure > 0) --syncsBeforeFailure;
    return file_ && std::fflush(file_) == 0;
  }

  bool close() {
    if (!file_) return false;
    const bool ok = std::fclose(file_) == 0;
    file_ = nullptr;
    return ok;
  }

  explicit operator bool() const { return file_ != nullptr; }

 private:
  std::FILE* file_ = nullptr;
};

class HalStorage {
 public:
  class ExclusiveStorage {};
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  std::string globalRoot;
  std::string resolve(const std::string& path) const {
    constexpr const char* prefix = "/.crosspoint";
    if (!globalRoot.empty() && path.compare(0, std::strlen(prefix), prefix) == 0)
      return globalRoot + path.substr(std::strlen(prefix));
    return path;
  }
  HalFile open(const char* path, int flags) {
    HalFile file;
    const auto mapped = resolve(path);
    if (flags & O_EXCL) file.openExclusive(mapped.c_str());
    else file.open(mapped.c_str(), flags == O_RDONLY ? "rb" : (flags & O_RDWR) ? "r+b" : "wb");
    return file;
  }

  bool exists(const char* path) const {
    std::FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    std::fclose(file);
    return true;
  }

  size_t syntheticEntries = 0;
  bool visitDirectoryChecked(const char* path, bool (*visitor)(const char*, bool, void*), void* context) {
    for (size_t i = 0; i < syntheticEntries; ++i)
      if (!visitor("synthetic-entry", false, context)) return false;
    std::error_code error;
    std::filesystem::directory_iterator entries(resolve(path), error);
    if (error) return false;
    for (const auto& entry : entries) {
      const auto name = entry.path().filename().string();
      const bool directory = entry.is_directory(error);
      if (error || !visitor(name.c_str(), directory, context)) return false;
    }
    return true;
  }
  bool findAsciiLongNamesChecked(const char* path, const char* const* names, size_t count, uint8_t& found, size_t maxEntries) {
    found = 0;
    uint8_t matches = 0;
    struct Scan { const char* const* names; size_t count; uint8_t& found; size_t maxEntries; size_t entries = 0; } scan{names, count, matches, maxEntries};
    const bool complete = visitDirectoryChecked(path, [](const char* name, bool, void* raw) {
      auto& scan = *static_cast<Scan*>(raw);
      if (++scan.entries > scan.maxEntries) return false;
      for (size_t i = 0; i < scan.count; ++i) if (!strcasecmp(name, scan.names[i])) scan.found |= 1u << i;
      return true;
    }, &scan);
    if (!complete) return false;
    found = matches;
    return true;
  }
  bool visitDirectoryIdentitiesChecked(const char* path,
      bool (*visitor)(bool, uint32_t, uint64_t, void*), void* context, size_t maxEntries) {
    for (size_t i = 0; i < syntheticEntries; ++i)
      if (!visitor(false, 0, 0, context)) return false;
    std::error_code error;
    std::filesystem::directory_iterator entries(resolve(path), error);
    if (error) return false;
    size_t entryCount = 0;
    for (const auto& entry : entries) {
      if (++entryCount > maxEntries) return false;
      const auto name = entry.path().filename().string();
      struct stat st{};
      if (::stat(entry.path().c_str(), &st)) return false;
      const bool directory = S_ISDIR(st.st_mode);
      uint32_t cluster = static_cast<uint32_t>(st.st_ino);
      if (!directory && st.st_size == 0 && HalFile::fakeEmptyCluster) cluster = HalFile::fakeEmptyCluster;
      if (!visitor(directory, cluster, directory ? 0 : st.st_size, context)) return false;
    }
    return true;
  }
  bool isPathDefinitelyAbsent(const std::string& path) const {
    std::error_code error;
    const auto p = std::filesystem::path(resolve(path));
    if (!std::filesystem::is_directory(p.parent_path(), error) || error) return false;
    return !std::filesystem::exists(p, error) && !error;
  }
  bool remove(const char* path) {
    if (path == failedRemove_) { failedRemove_.clear(); return false; }
    return std::remove(path) == 0;
  }
  void failNextRemove(std::string path) { failedRemove_ = std::move(path); }
  bool rename(const char* from, const char* to) {
    if (from == failedRenameFrom_ && to == failedRenameTo_) {
      clearFailures();
      return false;
    }
    return std::rename(from, to) == 0;
  }

  void failNextRename(std::string from, std::string to) {
    failedRenameFrom_ = std::move(from);
    failedRenameTo_ = std::move(to);
  }

  void clearFailures() {
    HalFile::failNextSync = false;
    HalFile::failNextRead = false;
    HalFile::fakeEmptyCluster = 0;
    syntheticEntries = 0;
    globalRoot.clear();
    HalFile::syncsBeforeFailure = -1;
    HalFile::writesBeforeFailure = -1;
    HalFile::writesBeforeShort = -1;
    failedRenameFrom_.clear();
    failedRenameTo_.clear();
    failedRemove_.clear();
  }

  bool openFileForRead(const char*, const char* path, HalFile& file) { return file.open(path, "rb"); }
  bool openFileForRead(const char*, const std::string& path, HalFile& file) { return file.open(path.c_str(), "rb"); }
  bool openFileForWrite(const char*, const char* path, HalFile& file) { return file.open(path, "wb"); }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) { return file.open(path.c_str(), "wb"); }

 private:
  std::string failedRemove_;
  std::string failedRenameFrom_;
  std::string failedRenameTo_;
};

#define Storage HalStorage::getInstance()
