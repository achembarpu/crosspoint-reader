#include <gtest/gtest.h>
#include <ArduinoJson.h>

#include <cstdlib>
#include <string>
#include <vector>

#include "BookmarkJson.h"
#include "BookmarkUtil.h"

namespace {
class FailingAllocator : public ArduinoJson::Allocator {
 public:
  explicit FailingAllocator(int allocations) : remaining(allocations) {}
  void* allocate(size_t size) override { return remaining-- > 0 ? std::malloc(size) : nullptr; }
  void deallocate(void* ptr) override { std::free(ptr); }
  void* reallocate(void* ptr, size_t size) override {
    return remaining-- > 0 ? std::realloc(ptr, size) : nullptr;
  }
 private:
  int remaining;
};

TEST(BookmarkJson, CollidingLegacyPathsHaveIndependentOwnedNamesAndAreNeverAdopted) {
  EXPECT_EQ(BookmarkUtil::getBookmarkPath("/a/b.epub"), BookmarkUtil::getBookmarkPath("/a_b.epub"));
  EXPECT_NE(BookmarkUtil::getOwnedBookmarkPath("/a/b.epub"), BookmarkUtil::getOwnedBookmarkPath("/a_b.epub"));
  std::vector<BookmarkEntry> records(2);
  records[0].summary = "unverified legacy";
  records[0].unverifiedOwnership = true;
  records[1].summary = "owned new bookmark";
  JsonDocument doc;
  ASSERT_TRUE(populateBookmarkJson(doc, records));
  const auto entries = doc["bookmarks"].as<JsonArrayConst>();
  ASSERT_EQ(entries.size(), 1u);
  EXPECT_STREQ(entries[0]["summary"], "owned new bookmark");
}

TEST(BookmarkJson, AllocationFailureRejectsTruncatedDocuments) {
  std::vector<BookmarkEntry> bookmarks(80);
  for (size_t i = 0; i < bookmarks.size(); ++i) {
    bookmarks[i].summary = "Bookmark text " + std::to_string(i) + std::string(100, 'x');
    bookmarks[i].name = "Name " + std::to_string(i);
    bookmarks[i].hasVisibleTextOffset = true;
    bookmarks[i].verifiedTextPosition = true;
    bookmarks[i].visibleTextOffset = i * 7;
  }
  unsigned failures = 0, successes = 0;
  for (int budget = 0; budget < 512; ++budget) {
    FailingAllocator allocator(budget);
    JsonDocument doc(&allocator);
    const bool complete = populateBookmarkJson(doc, bookmarks);
    if (!complete) {
      EXPECT_TRUE(doc.overflowed()) << budget;
      ++failures;
    } else {
      EXPECT_FALSE(doc.overflowed()) << budget;
      EXPECT_EQ(doc["bookmarks"].size(), bookmarks.size()) << budget;
      ++successes;
    }
  }
  EXPECT_GT(failures, 0u);
  EXPECT_GT(successes, 0u);
}
}  // namespace
