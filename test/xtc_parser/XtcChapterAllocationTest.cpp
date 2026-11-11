#include <HalStorage.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>

#include "XtcParser.h"

namespace allocations {
bool track = false;
bool failNothrowArray = false;
size_t largest = 0;
void record(size_t size) {
  if (track) largest = std::max(largest, size);
}
}  // namespace allocations

void* operator new(size_t size) {
  allocations::record(size);
  if (void* p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc();
}
void* operator new[](size_t size) { return ::operator new(size); }
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  allocations::record(size);
  return allocations::failNothrowArray ? nullptr : std::malloc(size ? size : 1);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }

namespace {
constexpr size_t CHAPTER_OFFSET = sizeof(xtc::XtcHeader);
constexpr size_t CHAPTER_SIZE = 96;
constexpr size_t TABLE_OFFSET = 3 * 1024 * 1024;

void createBook() {
  fake_xtc::bytes.assign(TABLE_OFFSET + 4 * sizeof(xtc::PageTableEntry), 0);
  fake_xtc::readsUntilFailure = -1;
  fake_xtc::failSeek = false;
  xtc::XtcHeader header{};
  header.magic = xtc::XTC_MAGIC;
  header.versionMajor = 1;
  header.pageCount = 4;
  header.hasChapters = 1;
  header.chapterOffset = CHAPTER_OFFSET;
  header.pageTableOffset = TABLE_OFFSET;
  std::memcpy(fake_xtc::bytes.data(), &header, sizeof(header));
  xtc::PageTableEntry first{};
  first.width = 480;
  first.height = 800;
  std::memcpy(fake_xtc::bytes.data() + TABLE_OFFSET, &first, sizeof(first));
}

void putChapter(size_t index, const char* name, uint16_t start, uint16_t end) {
  auto* p = fake_xtc::bytes.data() + CHAPTER_OFFSET + index * CHAPTER_SIZE;
  std::memcpy(p, name, std::min(std::strlen(name), size_t{80}));
  std::memcpy(p + 80, &start, sizeof(start));
  std::memcpy(p + 82, &end, sizeof(end));
}

struct TrackAllocations {
  TrackAllocations() {
    allocations::largest = 0;
    allocations::track = true;
  }
  ~TrackAllocations() {
    allocations::track = false;
    allocations::failNothrowArray = false;
  }
};
}  // namespace

TEST(XtcChapters, EmptyTerminatorDoesNotReserveForTheWholeFileGap) {
  createBook();
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
  ASSERT_TRUE(parser.hasChapters());
  size_t largest;
  size_t count;
  {
    TrackAllocations track;
    count = parser.getChapters().size();
    largest = allocations::largest;
  }
  EXPECT_EQ(count, 0u);
  EXPECT_FALSE(parser.hasChapters());
  EXPECT_LE(largest, 256u);
}

TEST(XtcChapters, KeepsValidChaptersAndSkipsInvalidRangesWithoutGapSizedAllocation) {
  createBook();
  putChapter(0, "First", 1, 3);
  putChapter(1, "Invalid", 9, 10);
  putChapter(2, "Last", 4, 9);
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
  size_t largest;
  {
    TrackAllocations track;
    const auto& chapters = parser.getChapters();
    largest = allocations::largest;
    ASSERT_EQ(chapters.size(), 2u);
    EXPECT_EQ(chapters[0].name, "First");
    EXPECT_EQ(chapters[0].startPage, 0);
    EXPECT_EQ(chapters[0].endPage, 2);
    EXPECT_EQ(chapters[1].name, "Last");
    EXPECT_EQ(chapters[1].startPage, 3);
    EXPECT_EQ(chapters[1].endPage, 3);
  }
  EXPECT_LE(largest, 1024u);
}

TEST(XtcChapters, AllocationFailureLeavesNoPartialChapters) {
  createBook();
  putChapter(0, "First", 1, 3);
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
  {
    TrackAllocations track;
    allocations::failNothrowArray = true;
    EXPECT_TRUE(parser.getChapters().empty());
  }
  EXPECT_FALSE(parser.hasChapters());
}

TEST(XtcChapters, ReadFailureLeavesNoPartialChapters) {
  createBook();
  putChapter(0, "First", 1, 3);
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
  fake_xtc::readsUntilFailure = 3;
  EXPECT_TRUE(parser.getChapters().empty());
  EXPECT_FALSE(parser.hasChapters());
}

TEST(XtcChapters, PreservesLongAndUnnamedChapterNames) {
  createBook();
  char name[81];
  std::memset(name, 'a', 80);
  name[80] = '\0';
  putChapter(0, name, 1, 1);
  putChapter(1, "", 2, 3);
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
  const auto chapters = parser.getChapters();
  ASSERT_EQ(chapters.size(), 2u);
  EXPECT_EQ(chapters[0].name, std::string(80, 'a'));
  EXPECT_TRUE(chapters[1].name.empty());
  EXPECT_EQ(chapters[1].startPage, 1);
}

TEST(XtcChapters, SecondPassReadFailureLeavesNoPartialChapters) {
  createBook();
  putChapter(0, "First", 1, 3);
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
  // Flag, offset, first chapter and terminator succeed; next read fails.
  fake_xtc::readsUntilFailure = 4;
  EXPECT_TRUE(parser.getChapters().empty());
  EXPECT_FALSE(parser.hasChapters());
}
