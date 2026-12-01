#pragma once
#include <string>

class BookmarkUtil {
 public:
  static std::string getBookmarksDir();
  static std::string getBookmarkPath(const std::string& bookPath);
  // New snapshots use a separate namespace and a full-path owner marker.
  static std::string getOwnedBookmarksDir();
  static std::string getOwnedBookmarkPath(const std::string& bookPath);
  static std::string sanitizeBookmarkSummary(std::string summary);
};
