#pragma once
#include <algorithm>
#include <string>
struct BookmarkUtil {
  static std::string getBookmarkPath(const std::string& path) {
    std::string name = path.substr(1);
    std::replace(name.begin(), name.end(), '/', '_');
    auto dot = name.find_last_of('.');
    if (dot != std::string::npos) name.resize(dot);
    return "/.crosspoint/bookmarks/" + name + ".json";
  }
};
