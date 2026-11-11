#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

constexpr int O_WRONLY = 1, O_CREAT = 2, O_EXCL = 4, O_TRUNC = 8;
namespace fake {
constexpr const char* dir = "/.crosspoint/.transfer";
constexpr const char* meta = "/.crosspoint/.transfer/active.meta";
constexpr const char* stage = "/.crosspoint/.transfer/active.part";
constexpr const char* backup = "/.crosspoint/.transfer/active.bak";
struct Node {
  std::string bytes;
  bool directory = false;
};
enum class RenameFault { None, NoMutation, AliasThenFail, MoveThenFail };
inline std::map<std::string, std::shared_ptr<Node>> files;
inline std::vector<std::string> operations;
inline std::set<std::string> failClose;
inline std::set<std::string> failRemove;
inline std::set<std::string> removeThenFail;
inline std::string failReadPath;
inline std::string failWritePath;
inline int readsUntilFailure = -1;
inline int writesUntilFailure = -1;
inline bool exactPath = true;
inline RenameFault renameFault = RenameFault::None;
inline void reset() {
  files.clear();
  operations.clear();
  failClose.clear();
  failRemove.clear();
  removeThenFail.clear();
  failReadPath.clear();
  failWritePath.clear();
  readsUntilFailure = writesUntilFailure = -1;
  exactPath = true;
  renameFault = RenameFault::None;
}
inline void add(const std::string& path, const std::string& bytes, bool directory = false) {
  files[path] = std::make_shared<Node>(Node{bytes, directory});
}
inline bool fail(int& remaining) {
  if (remaining < 0) return false;
  if (remaining == 0) return true;
  --remaining;
  return false;
}
}  // namespace fake

class HalFile {
 public:
  std::shared_ptr<fake::Node> node;
  std::string path;
  size_t pos = 0;
  bool writable = false;
  explicit operator bool() const { return static_cast<bool>(node); }
  bool isDirectory() const { return node && node->directory; }
  uint64_t fileSize64() const { return node->bytes.size(); }
  int read(void* out, size_t requested) {
    if (path == fake::failReadPath && fake::fail(fake::readsUntilFailure)) return -1;
    const size_t count = std::min(requested, node->bytes.size() - pos);
    memcpy(out, node->bytes.data() + pos, count);
    pos += count;
    return static_cast<int>(count);
  }
  size_t write(const uint8_t* bytes, size_t count) {
    if (path == fake::failWritePath && fake::fail(fake::writesUntilFailure)) return 0;
    node->bytes.append(reinterpret_cast<const char*>(bytes), count);
    return count;
  }
  bool close() {
    const bool ok = !fake::failClose.count(path);
    node.reset();
    return ok;
  }
};

class HalStorage {
 public:
  struct ExclusiveStorage {};
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }
  bool exists(const char* path) { return fake::files.count(path) != 0; }
  bool hasExactPathSpelling(const std::string&, bool) { return fake::exactPath; }
  bool mkdir(const char* path, bool = true) {
    if (exists(path)) return false;
    fake::add(path, "", true);
    return true;
  }
  HalFile open(const char* path, int flags = 0) {
    if ((flags & O_CREAT) && (flags & O_EXCL)) {
      if (exists(path)) return {};
      fake::add(path, "");
      return {fake::files[path], path, 0, true};
    }
    if (flags & O_TRUNC) {
      if (!exists(path)) fake::add(path, "");
      fake::files[path]->bytes.clear();
      return {fake::files[path], path, 0, true};
    }
    const auto it = fake::files.find(path);
    return it == fake::files.end() ? HalFile{} : HalFile{it->second, path, 0, false};
  }
  bool remove(const char* path) {
    fake::operations.emplace_back(std::string("remove ") + path);
    if (fake::failRemove.count(path)) return false;
    auto it = fake::files.find(path);
    if (it == fake::files.end()) return false;
    // Model FAT freeing a shared chain: other directory entries become corrupt.
    for (const auto& [otherPath, node] : fake::files) {
      if (otherPath != path && node == it->second) {
        node->bytes.clear();
        break;
      }
    }
    fake::files.erase(it);
    return !fake::removeThenFail.count(path);
  }
  bool rmdir(const char* path) { return remove(path); }
  bool rename(const char* from, const char* to) {
    fake::operations.emplace_back(std::string("rename ") + from + " -> " + to);
    if (!exists(from) || exists(to) || fake::renameFault == fake::RenameFault::NoMutation) return false;
    fake::files[to] = fake::files[from];
    if (fake::renameFault != fake::RenameFault::AliasThenFail) fake::files.erase(from);
    return fake::renameFault == fake::RenameFault::None;
  }
};
#define Storage HalStorage::getInstance()
