#pragma once
#include <functional>
#include <map>
#include <string>
class HalStorage {
 public:
  struct ExclusiveStorage {};
};
struct FakeStorage {
  using Visitor = bool (*)(const char*, bool, void*);
  std::map<std::string, bool> entries;
  std::map<std::string, std::string> contents;
  int failScan = 0, scans = 0;
  std::string failRemove;
  bool visitDirectoryChecked(const char* path, Visitor visitor, void* context) {
    ++scans;
    if (failScan == scans) return false;
    const std::string base = std::string(path) + "/";
    auto copy = entries;
    for (const auto& [name, isDir] : copy) {
      if (name.compare(0, base.size(), base)) continue;
      const auto child = name.substr(base.size());
      if (child.find('/') != std::string::npos) continue;
      if (!visitor(child.c_str(), isDir, context)) return false;
    }
    return true;
  }
  bool remove(const char* path) {
    if (failRemove == path || entries.erase(path) != 1) return false;
    contents.erase(path);
    return true;
  }
  bool removeDir(const char* path) {
    if (failRemove == path || !entries.erase(path)) return false;
    const std::string prefix = std::string(path) + "/";
    for (auto it = entries.begin(); it != entries.end();)
      if (it->first.compare(0, prefix.size(), prefix) == 0)
        it = entries.erase(it);
      else
        ++it;
    return true;
  }
};
extern FakeStorage Storage;
