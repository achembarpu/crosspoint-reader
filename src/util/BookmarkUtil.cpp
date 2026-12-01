#include "BookmarkUtil.h"

#include <algorithm>
#include <cstdint>
#include <string>

std::string BookmarkUtil::getBookmarksDir() { return "/.crosspoint/bookmarks/"; }

std::string BookmarkUtil::getBookmarkPath(const std::string& bookPath) {
  // remove leading slash and replace internal slashes to create a flat filename
  std::string bookName = std::string(bookPath).erase(0, 1);
  std::replace(bookName.begin(), bookName.end(), '/', '_');
  std::replace(bookName.begin(), bookName.end(), '\\', '_');
  const size_t lastDot = bookName.find_last_of('.');
  if (lastDot != std::string::npos) {
    bookName.erase(lastDot);
  }
  bookName += ".json";
  return getBookmarksDir() + bookName;
}

std::string BookmarkUtil::getOwnedBookmarksDir() { return "/.crosspoint/bookmarks-owned"; }

std::string BookmarkUtil::getOwnedBookmarkPath(const std::string& bookPath) {
  // A hash is only a bounded filename. The checked owner marker contains the
  // entire book path; a hash collision makes the slot unavailable, never owned.
  uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char byte : bookPath) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  char suffix[17];
  constexpr char hex[] = "0123456789abcdef";
  for (int i = 15; i >= 0; --i) { suffix[i] = hex[hash & 15]; hash >>= 4; }
  suffix[16] = '\0';
  return getOwnedBookmarksDir() + "/" + suffix + ".json";
}

std::string BookmarkUtil::sanitizeBookmarkSummary(std::string summary) {
  summary.erase(
      std::unique(summary.begin(), summary.end(), [](char a, char b) { return std::isspace(a) && std::isspace(b); }),
      summary.end());
  summary.erase(std::remove(summary.begin(), summary.end(), '\n'), summary.end());
  summary.erase(summary.begin(),
                std::find_if(summary.begin(), summary.end(), [](unsigned char ch) { return !std::isspace(ch); }));
  summary.erase(
      std::find_if(summary.rbegin(), summary.rend(), [](unsigned char ch) { return !std::isspace(ch); }).base(),
      summary.end());
  if (summary.size() > 72) {
    summary.resize(72);
  }
  return summary;
}
