#pragma once
#include <ArduinoJson.h>
#include <HalStorage.h>

#include <string>
#include <vector>
struct RecentBook {
  std::string path;
  std::string coverBmpPath;
};
struct RecentBooksStore {
  static constexpr int MAX_RECENT_BOOKS = 10;
  std::vector<RecentBook> books;
  bool failSave = false;
  static const char* getFilePath() { return "/.crosspoint/recent.json"; }
  const auto& getBooks() const { return books; }
  void toJson(JsonDocument& doc) const { doc.text = books.empty() ? "" : books[0].path; }
  bool updatePath(const std::string& from, const std::string& to, const std::string& oldCache,
                  const std::string& newCache) {
    for (auto& book : books)
      if (book.path == from) {
        book.path = to;
        if (book.coverBmpPath.rfind(oldCache, 0) == 0)
          book.coverBmpPath = newCache + book.coverBmpPath.substr(oldCache.size());
        if (failSave) return false;
        fake::add(getFilePath(), to);
      }
    return true;
  }
};
inline RecentBooksStore fakeRecent;
#define RECENT_BOOKS fakeRecent
