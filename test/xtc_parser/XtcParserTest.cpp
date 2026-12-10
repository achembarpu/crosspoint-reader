#include <HalStorage.h>
#include <XtcParser.h>
#include <gtest/gtest.h>

#include <cstring>
#include <limits>
#include <vector>

using namespace xtc;

namespace {

constexpr const char* kPath = "/book.xtc";
constexpr uint16_t kSide = 8;
constexpr uint8_t kFill = 0x55;

// 1-bit pages are row-major ((w+7)/8 * h); 2-bit pages are two column-major planes (w * ceil(h/8) * 2).
uint32_t payloadSize(uint32_t pageMagic) { return pageMagic == XTH_MAGIC ? kSide * ((kSide + 7) / 8) * 2 : 8; }

// One-page book: header, one page table entry, one page.
std::vector<uint8_t> buildBook(uint32_t containerMagic, uint32_t pageMagic) {
  XtcHeader header{};
  header.magic = containerMagic;
  header.versionMajor = 1;
  header.pageCount = 1;
  header.pageTableOffset = sizeof(XtcHeader);
  header.dataOffset = sizeof(XtcHeader) + sizeof(PageTableEntry);

  XtgPageHeader page{};
  page.magic = pageMagic;
  page.width = kSide;
  page.height = kSide;
  page.dataSize = payloadSize(pageMagic);

  PageTableEntry entry{header.dataOffset, static_cast<uint32_t>(sizeof(XtgPageHeader) + page.dataSize), kSide, kSide};

  std::vector<uint8_t> bytes(header.dataOffset + sizeof(XtgPageHeader) + page.dataSize, kFill);
  std::memcpy(bytes.data(), &header, sizeof(header));
  std::memcpy(bytes.data() + header.pageTableOffset, &entry, sizeof(entry));
  std::memcpy(bytes.data() + header.dataOffset, &page, sizeof(page));
  return bytes;
}

PageTableEntry* firstEntry(std::vector<uint8_t>& bytes) {
  return reinterpret_cast<PageTableEntry*>(bytes.data() + sizeof(XtcHeader));
}

struct DepthCase {
  const char* name;
  uint32_t containerMagic;
  uint32_t pageMagic;
  uint8_t expectedDepth;
};

class XtcParserDepth : public ::testing::TestWithParam<DepthCase> {};

// Matching files keep working, and mismatched ones (xtctool writes "XTC\0" around
// "XTH\0" pages) follow the bit depth of their pages.
TEST_P(XtcParserDepth, BitDepthFollowsPagesAndPageLoads) {
  const DepthCase& c = GetParam();
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);
  EXPECT_EQ(parser.getBitDepth(), c.expectedDepth);

  PageInfo info{};
  ASSERT_TRUE(parser.getPageInfo(0, info));
  EXPECT_EQ(info.bitDepth, c.expectedDepth);

  const size_t expected = payloadSize(c.pageMagic);
  uint8_t buffer[64]{};
  ASSERT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), expected);
  for (size_t i = 0; i < expected; i++) EXPECT_EQ(buffer[i], kFill) << "byte " << i;

  EXPECT_EQ(parser.loadPage(0, buffer, expected - 1), 0u);
  EXPECT_EQ(parser.getLastError(), XtcError::MEMORY_ERROR);

  size_t streamed = 0;
  const XtcError status = parser.loadPageStreaming(
      0,
      [&](const uint8_t* data, size_t size, size_t offset) {
        EXPECT_EQ(offset, streamed);
        for (size_t i = 0; i < size; i++) EXPECT_EQ(data[i], kFill);
        streamed += size;
      },
      3);
  EXPECT_EQ(status, XtcError::OK);
  EXPECT_EQ(streamed, expected);
}

INSTANTIATE_TEST_SUITE_P(Containers, XtcParserDepth,
                         ::testing::Values(DepthCase{"XtcWithXtgPages", XTC_MAGIC, XTG_MAGIC, 1},
                                           DepthCase{"XtchWithXthPages", XTCH_MAGIC, XTH_MAGIC, 2},
                                           DepthCase{"XtcWithXthPages", XTC_MAGIC, XTH_MAGIC, 2},
                                           DepthCase{"XtchWithXtgPages", XTCH_MAGIC, XTG_MAGIC, 1}),
                         [](const ::testing::TestParamInfo<DepthCase>& info) { return info.param.name; });

// An unknown first-page magic does not override the container; the page is still rejected.
TEST(XtcParser, UnknownPageMagicKeepsContainerDepth) {
  for (const uint32_t container : {XTC_MAGIC, XTCH_MAGIC}) {
    Storage.setFile(kPath, buildBook(container, 0x12345678));
    XtcParser parser;
    ASSERT_EQ(parser.open(kPath), XtcError::OK);
    EXPECT_EQ(parser.getBitDepth(), container == XTCH_MAGIC ? 2 : 1);
    uint8_t buffer[64]{};
    EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
    EXPECT_EQ(parser.getLastError(), XtcError::INVALID_MAGIC);
  }
}

// A first-page offset beyond the file (including one that would overflow offset + 4)
// is ignored by the probe: open still succeeds with the container depth, the page fails.
TEST(XtcParser, OutOfRangeFirstPageOffsetKeepsContainerDepth) {
  for (const uint64_t offset : {uint64_t{1} << 40, std::numeric_limits<uint64_t>::max() - 1}) {
    auto bytes = buildBook(XTC_MAGIC, XTH_MAGIC);
    firstEntry(bytes)->dataOffset = offset;
    Storage.setFile(kPath, std::move(bytes));
    XtcParser parser;
    ASSERT_EQ(parser.open(kPath), XtcError::OK);
    EXPECT_EQ(parser.getBitDepth(), 1);
    uint8_t buffer[64]{};
    EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
  }
}

// A first page cut off inside its magic is ignored the same way.
TEST(XtcParser, TruncatedFirstPageKeepsContainerDepth) {
  auto bytes = buildBook(XTC_MAGIC, XTH_MAGIC);
  bytes.resize(sizeof(XtcHeader) + sizeof(PageTableEntry) + 2);
  Storage.setFile(kPath, std::move(bytes));
  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);
  EXPECT_EQ(parser.getBitDepth(), 1);
  uint8_t buffer[64]{};
  EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
}

}  // namespace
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
    xtc::PageInfo info{};
    EXPECT_FALSE(parser.getPageInfo(0, info));
    fake_xtc::failSpecificSeek = false;
    fake_xtc::readsUntilFailure = -1;
    fake_xtc::shortRead = false;
    ASSERT_EQ(parser.open("/book.xtc"), xtc::XtcError::OK);
    EXPECT_EQ(parser.getBitDepth(), 2);
  }
}
