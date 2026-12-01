#include <HalStorage.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

#include "XtcParser.h"

namespace allocations {
bool track = false;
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
  return std::malloc(size ? size : 1);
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
  fake_xtc::failSpecificSeek = false;
  fake_xtc::shortRead = false;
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
  ~TrackAllocations() { allocations::track = false; }
};
}  // namespace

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

TEST(XtcChapters, ReadFailureLeavesNoPartialChapters) {
  createBook();
  putChapter(0, "First", 1, 3);
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
  fake_xtc::readsUntilFailure = 3;
  EXPECT_TRUE(parser.getChapters().empty());
  EXPECT_FALSE(parser.hasChapters());
}

namespace {
uint64_t buildDepthBook(uint32_t container, uint32_t firstMagic, uint32_t secondMagic) {
  fake_xtc::readsUntilFailure = -1;
  fake_xtc::failSeek = false;
  fake_xtc::failSpecificSeek = false;
  fake_xtc::shortRead = false;
  constexpr size_t count = 2;
  constexpr uint16_t side = 8;
  xtc::XtcHeader header{};
  header.magic = container;
  header.versionMajor = 1;
  header.pageCount = count;
  header.pageTableOffset = sizeof(header);
  header.dataOffset = sizeof(header) + count * sizeof(xtc::PageTableEntry);
  fake_xtc::bytes.assign(header.dataOffset, 0);
  std::memcpy(fake_xtc::bytes.data(), &header, sizeof(header));
  const uint32_t magics[] = {firstMagic, secondMagic};
  for (size_t i = 0; i < count; ++i) {
    xtc::XtgPageHeader page{};
    page.magic = magics[i];
    page.width = page.height = side;
    page.dataSize = magics[i] == xtc::XTH_MAGIC ? 16 : 8;
    xtc::PageTableEntry entry{};
    entry.dataOffset = fake_xtc::bytes.size();
    entry.dataSize = sizeof(page) + page.dataSize;
    entry.width = entry.height = side;
    std::memcpy(fake_xtc::bytes.data() + sizeof(header) + i * sizeof(entry), &entry, sizeof(entry));
    const auto offset = fake_xtc::bytes.size();
    fake_xtc::bytes.resize(offset + entry.dataSize, 0x55);
    std::memcpy(fake_xtc::bytes.data() + offset, &page, sizeof(page));
  }
  return header.dataOffset;
}
}  // namespace

TEST(XtcDepth, UsesFirstPageForMatchingAndMismatchedContainers) {
  struct Case {
    uint32_t container, page;
    uint8_t depth;
  };
  for (const Case c : {Case{xtc::XTC_MAGIC, xtc::XTG_MAGIC, 1}, Case{xtc::XTCH_MAGIC, xtc::XTH_MAGIC, 2},
                       Case{xtc::XTC_MAGIC, xtc::XTH_MAGIC, 2}, Case{xtc::XTCH_MAGIC, xtc::XTG_MAGIC, 1}}) {
    buildDepthBook(c.container, c.page, c.page);
    xtc::XtcParser parser;
    ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
    ASSERT_EQ(parser.getBitDepth(), c.depth);
    xtc::PageInfo info{};
    ASSERT_TRUE(parser.getPageInfo(0, info));
    EXPECT_EQ(info.bitDepth, c.depth);
    uint8_t buffer[16]{};
    EXPECT_EQ(parser.loadPage(1, buffer, sizeof(buffer)), c.depth == 2 ? 16u : 8u);
    size_t streamed = 0;
    EXPECT_EQ(
        parser.loadPageStreaming(0, [&](const uint8_t*, size_t n, size_t) { streamed += n; }, 3), xtc::XtcError::OK);
    EXPECT_EQ(streamed, c.depth == 2 ? 16u : 8u);
  }
}

TEST(XtcDepth, MixedPagesFailRatherThanDecodeWithWrongDepth) {
  for (const bool firstGray : {false, true}) {
    buildDepthBook(xtc::XTC_MAGIC, firstGray ? xtc::XTH_MAGIC : xtc::XTG_MAGIC,
                   firstGray ? xtc::XTG_MAGIC : xtc::XTH_MAGIC);
    xtc::XtcParser parser;
    ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
    uint8_t buffer[16]{};
    ASSERT_GT(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
    EXPECT_EQ(parser.loadPage(1, buffer, sizeof(buffer)), 0u);
    EXPECT_EQ(parser.getLastError(), xtc::XtcError::INVALID_MAGIC);
    size_t streamed = 0;
    EXPECT_EQ(parser.loadPageStreaming(
                  1, [&](const uint8_t*, size_t n, size_t) { streamed += n; }, 3),
              xtc::XtcError::READ_ERROR);
    EXPECT_EQ(streamed, 0u);
  }
}

TEST(XtcDepth, UnknownAndOutOfBoundsMagicKeepContainerFallback) {
  for (uint32_t container : {xtc::XTC_MAGIC, xtc::XTCH_MAGIC}) {
    buildDepthBook(container, 0x12345678, xtc::XTG_MAGIC);
    xtc::XtcParser parser;
    ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
    EXPECT_EQ(parser.getBitDepth(), container == xtc::XTCH_MAGIC ? 2 : 1);
    uint8_t buffer[16]{};
    EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
    EXPECT_EQ(parser.getLastError(), xtc::XtcError::INVALID_MAGIC);
  }
  for (const uint64_t invalid : {uint64_t{1} << 40, std::numeric_limits<uint64_t>::max()}) {
    buildDepthBook(xtc::XTC_MAGIC, xtc::XTH_MAGIC, xtc::XTH_MAGIC);
    std::memcpy(fake_xtc::bytes.data() + sizeof(xtc::XtcHeader), &invalid, sizeof(invalid));
    xtc::XtcParser parser;
    ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
    EXPECT_EQ(parser.getBitDepth(), 1);
    uint8_t buffer[16]{};
    EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
  }
  const auto entryOffset = buildDepthBook(xtc::XTC_MAGIC, xtc::XTH_MAGIC, xtc::XTH_MAGIC);
  const uint32_t declaredSize = 2;
  std::memcpy(fake_xtc::bytes.data() + sizeof(xtc::XtcHeader) + offsetof(xtc::PageTableEntry, dataSize), &declaredSize,
              sizeof(declaredSize));
  fake_xtc::failSpecificSeek = true;
  fake_xtc::failedSeekOffset = entryOffset;
  xtc::XtcParser smallEntry;
  ASSERT_EQ(smallEntry.open("/book.xtc"), xtc::XtcError::OK);
  EXPECT_EQ(smallEntry.getBitDepth(), 1);
  const auto offset = buildDepthBook(xtc::XTC_MAGIC, xtc::XTH_MAGIC, xtc::XTH_MAGIC);
  fake_xtc::bytes.resize(offset + 2);
  xtc::XtcParser parser;
  ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
  EXPECT_EQ(parser.getBitDepth(), 1);
  uint8_t buffer[16]{};
  EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
}

TEST(XtcDepth, ProbeReadAndSeekFailureAreRetryable) {
  for (const int failure : {0, 1, 2}) {
    const auto first = buildDepthBook(xtc::XTC_MAGIC, xtc::XTH_MAGIC, xtc::XTH_MAGIC);
    if (failure == 0) {
      fake_xtc::failSpecificSeek = true;
      fake_xtc::failedSeekOffset = first;
    }
    if (failure == 1) fake_xtc::readsUntilFailure = 2;
    if (failure == 2) {
      fake_xtc::shortRead = true;
      fake_xtc::shortReadOffset = first;
    }
    xtc::XtcParser parser;
    EXPECT_EQ(parser.open("/book.xtc"), xtc::XtcError::READ_ERROR);
    EXPECT_FALSE(parser.isOpen());
    fake_xtc::failSpecificSeek = false;
    fake_xtc::readsUntilFailure = -1;
    fake_xtc::shortRead = false;
    ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
    EXPECT_EQ(parser.getBitDepth(), 2);
  }
}
