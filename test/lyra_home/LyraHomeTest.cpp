#include <BookProgress.h>
#include <FakeProgress.h>
#include <LyraProgressLayout.h>
#include <gtest/gtest.h>

TEST(LyraProgressLayout, RequiresAvailableProgressAndRoomForAllContent) {
  EXPECT_FALSE(lyraProgressFits(-1, 150, 40, 180, 90, 30, 20));
  EXPECT_TRUE(lyraProgressFits(0, 150, 40, 180, 90, 30, 20));
  EXPECT_TRUE(lyraProgressFits(100, 150, 40, 180, 90, 30, 20));
  EXPECT_FALSE(lyraProgressFits(101, 150, 40, 180, 90, 30, 20));
  EXPECT_FALSE(lyraProgressFits(50, 39, 40, 180, 90, 30, 20));
  EXPECT_FALSE(lyraProgressFits(50, 2, 1, 180, 90, 30, 20));
  EXPECT_FALSE(lyraProgressFits(50, 150, 40, 173, 90, 30, 20));
  EXPECT_TRUE(lyraProgressFits(50, 150, 40, 174, 90, 30, 20));
}

TEST(LyraBookProgress, DoesNotLoadMetadataWithoutCheckedProgress) {
  for (const char* path : {"/book.epub", "/book.txt", "/book.md", "/book.xtc"}) {
    fake::reset();
    fake::progressAvailable = false;
    EXPECT_EQ(loadBookProgress(path), -1);
    EXPECT_EQ(fake::epubLoads + fake::xtcLoads, 0);
  }
}

TEST(LyraBookProgress, UsesSavedEpubPageAndEndOfBook) {
  for (size_t size : {4u, 6u, 10u, 11u, 27u}) {
    fake::reset();
    fake::bytes.assign(size, 0);
    fake::bytes[0] = 1;
    fake::bytes[2] = 5;
    if (size >= 6) fake::bytes[4] = 10;
    EXPECT_EQ(loadBookProgress("/book.epub"), size >= 6 ? 75 : 50);
    EXPECT_EQ(fake::epubLoads, 1);
  }
  fake::bytes[0] = 2;
  EXPECT_EQ(loadBookProgress("/book.epub"), 100);
  fake::bytes[0] = 3;
  EXPECT_EQ(loadBookProgress("/book.epub"), -1);
}

TEST(LyraBookProgress, XtcAndUnavailableMetadata) {
  fake::reset();
  fake::bytes = {5, 0, 0, 0};
  EXPECT_EQ(loadBookProgress("/book.xtc"), 50);
  fake::bytes[0] = 10;
  EXPECT_EQ(loadBookProgress("/book.xtc"), 100);
  fake::metadataAvailable = false;
  EXPECT_EQ(loadBookProgress("/book.xtc"), -1);
  EXPECT_EQ(loadBookProgress("/book.epub"), -1);
}
