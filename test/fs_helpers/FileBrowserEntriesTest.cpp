#include <gtest/gtest.h>

#include <cstdio>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "FileBrowserEntries.h"

namespace {
int allocationFailuresAfter = -1;
}

void* operator new(size_t size, const std::nothrow_t&) noexcept {
  if (allocationFailuresAfter == 0) return nullptr;
  if (allocationFailuresAfter > 0) --allocationFailuresAfter;
  try { return ::operator new(size); } catch (...) { return nullptr; }
}
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  if (allocationFailuresAfter == 0) return nullptr;
  if (allocationFailuresAfter > 0) --allocationFailuresAfter;
  try { return ::operator new[](size); } catch (...) { return nullptr; }
}

namespace {
struct Entry { std::string name; bool directory = false; };
class File {
 public:
  explicit File(const Entry* entry = nullptr) : entry(entry) {}
  explicit operator bool() const { return entry != nullptr; }
  void getName(char* name, size_t size) const { snprintf(name, size, "%s", entry->name.c_str()); }
  bool isDirectory() const { return entry->directory; }
 private:
  const Entry* entry;
};
class Directory {
 public:
  explicit Directory(std::vector<Entry> entries) : entries(std::move(entries)) {}
  void rewindDirectory() { ++rewinds; next = 0; }
  File openNextFile() { return next < entries.size() ? File(&entries[next++]) : File(); }
  int rewinds = 0;
 private:
  std::vector<Entry> entries;
  size_t next = 0;
};
std::vector<std::string> contents(const FileBrowserEntries& list) {
  std::vector<std::string> result;
  for (size_t i = 0; i < list.size(); ++i) result.emplace_back(list[i]);
  return result;
}
TEST(FileBrowserEntries, OneScanFiltersAndSorts) {
  Directory directory({{"Book10.EPUB"}, {"folder", true}, {".secret.epub"}, {"Book2.txt"}, {"image.PNG"},
                       {"system.bin"}, {"data.zip"}, {"System Volume Information", true}, {"日本語.xtc"}});
  char name[500];
  FileBrowserEntries list;
  ASSERT_TRUE(list.load(directory, name, sizeof(name), false, false));
  EXPECT_EQ(directory.rewinds, 1);
  EXPECT_EQ(contents(list), (std::vector<std::string>{"folder/", "Book2.txt", "Book10.EPUB", "image.PNG", "日本語.xtc"}));
}
TEST(FileBrowserEntries, PickerAndHiddenEntries) {
  Directory directory({{".secret.bin"}, {"file.bin"}, {"folder", true}, {"book.epub"}});
  char name[500];
  FileBrowserEntries list;
  ASSERT_TRUE(list.load(directory, name, sizeof(name), true, true));
  EXPECT_EQ(contents(list), (std::vector<std::string>{"folder/", ".secret.bin", "file.bin"}));
}
TEST(FileBrowserEntries, LargeDirectoryAndLongNames) {
  std::vector<Entry> fixture;
  for (int i = 2000; i > 0; --i) fixture.push_back({"book" + std::to_string(i) + ".epub"});
  fixture.push_back({std::string(490, 'a') + ".epub"});
  Directory directory(std::move(fixture));
  char name[500];
  FileBrowserEntries list;
  ASSERT_TRUE(list.load(directory, name, sizeof(name), false, false));
  ASSERT_EQ(list.size(), 2001u);
  EXPECT_EQ(list[1], "book1.epub");
  EXPECT_EQ(list[2000], "book2000.epub");
  list.clear();
  EXPECT_TRUE(list.empty());
}
TEST(FileBrowserEntries, CheckedAllocationFailuresLeaveNoPartialList) {
  Directory directory({{"book.epub"}, {"book2.epub"}});
  char name[500];
  FileBrowserEntries list;
  for (int failure = 0; failure < 2; ++failure) {
    allocationFailuresAfter = failure;
    const bool ok = list.load(directory, name, sizeof(name), false, false);
    allocationFailuresAfter = -1;
    EXPECT_FALSE(ok);
    EXPECT_TRUE(list.empty());
  }
  ASSERT_TRUE(list.load(directory, name, sizeof(name), false, false));
  EXPECT_EQ(list.size(), 2u);
}
TEST(FileBrowserEntries, ArrayGrowthFailureClearsEarlierBlocks) {
  std::vector<Entry> fixture;
  for (int i = 0; i < 10; ++i) fixture.push_back({"book" + std::to_string(i) + ".epub"});
  Directory directory(std::move(fixture));
  char name[500];
  FileBrowserEntries list;
  allocationFailuresAfter = 2;
  const bool ok = list.load(directory, name, sizeof(name), false, false);
  allocationFailuresAfter = -1;
  EXPECT_FALSE(ok);
  EXPECT_TRUE(list.empty());
}
}  // namespace
