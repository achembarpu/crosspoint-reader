#include <Epub/Page.h>
#include <Epub/SectionBuildPageTable.h>
#include <Epub/parsers/ChapterHtmlSlimParser.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>

namespace {
int failNothrowAfter = -1;
size_t failArrayBytes = 0;
bool failAllocation() {
  if (failNothrowAfter < 0) return false;
  if (failNothrowAfter-- > 0) return false;
  failNothrowAfter = -1;
  return true;
}
}  // namespace

void* operator new(size_t size, const std::nothrow_t&) noexcept {
  if (failAllocation()) return nullptr;
  try {
    return ::operator new(size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  if (failArrayBytes != 0 && size == failArrayBytes) {
    failArrayBytes = 0;
    return nullptr;
  }
  if (failAllocation()) return nullptr;
  try {
    return ::operator new[](size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void operator delete(void* ptr, const std::nothrow_t&) noexcept { ::operator delete(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { ::operator delete[](ptr); }

TEST(PageLineAllocation, RetriesAllocationFailuresButNotReadFailures) {
  const auto path = std::filesystem::temp_directory_path() / "crosspoint-line-allocation-test.bin";
  const auto outputPath = std::filesystem::temp_directory_path() / "crosspoint-line-allocation-output.bin";
  std::vector<std::string> words(20, "one");
  words.back() = "two";
  const std::vector<int16_t> positions(20, 1);
  const std::vector<EpdFontFamily::Style> styles(20, EpdFontFamily::REGULAR);
  std::vector<std::string> ruby(20);
  ruby[18] = "ruby";
  auto block = std::make_unique<TextBlock>(words, positions, styles, std::vector<uint8_t>{}, std::vector<uint16_t>{},
                                           BlockStyle{}, ruby);
  ASSERT_TRUE(block->valid());
  PageLine original(std::move(block), 3, 7);
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    ASSERT_TRUE(original.serialize(file));
  }
  // Retry in the separate path if the combined object could not be allocated.
  for (int failure : {-1, 0}) {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    failNothrowAfter = failure;
    auto restored = PageLine::deserialize(file);
    EXPECT_EQ(failNothrowAfter, -1) << failure;
    ASSERT_NE(restored, nullptr) << failure;
    EXPECT_EQ(restored->xPos, 3);
    EXPECT_EQ(restored->yPos, 7);
    EXPECT_STREQ(restored->getBlock()->wordText(19), "two");
    EXPECT_EQ(restored->getBlock()->getRubyTexts(), ruby);
    {
      HalFile output;
      ASSERT_TRUE(output.open(outputPath.c_str(), "wb"));
      ASSERT_TRUE(restored->serialize(output));
    }
    std::ifstream originalBytes(path, std::ios::binary), restoredBytes(outputPath, std::ios::binary);
    const std::string originalData((std::istreambuf_iterator<char>(originalBytes)), {});
    const std::string restoredData((std::istreambuf_iterator<char>(restoredBytes)), {});
    EXPECT_EQ(restoredData, originalData);
  }
  {
    bool pageHasRuby = false;
    for (int i = 0; i < 2; ++i) {
      HalFile file;
      ASSERT_TRUE(file.open(path.c_str(), "rb"));
      auto restored = PageLine::deserialize(file, &pageHasRuby);
      ASSERT_NE(restored, nullptr);
      EXPECT_TRUE(pageHasRuby);
      EXPECT_EQ(restored->getBlock()->getRubyTexts(), ruby);
    }
  }
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    HalFileTest::failNextSeek = true;
    EXPECT_EQ(PageLine::deserialize(file), nullptr);
    EXPECT_FALSE(HalFileTest::failNextSeek);
  }
  // The plain line retries if the inline arena or the sized-font table cannot be allocated.
  {
    auto sizedBlock =
        std::make_unique<TextBlock>(words, positions, styles, std::vector<uint8_t>{}, std::vector<uint16_t>{});
    const uint8_t slots[20] = {1};
    const int32_t fonts[TextBlock::MAX_WORD_FONTS] = {17, 0, 0};
    ASSERT_TRUE(sizedBlock->setWordFonts(slots, fonts));
    PageLine sizedLine(std::move(sizedBlock), 3, 7);
    {
      HalFile file;
      ASSERT_TRUE(file.open(outputPath.c_str(), "wb"));
      ASSERT_TRUE(sizedLine.serialize(file));
    }
    for (int failure : {1, 2}) {
      HalFile file;
      ASSERT_TRUE(file.open(outputPath.c_str(), "rb"));
      failNothrowAfter = failure;
      auto restored = PageLine::deserialize(file);
      EXPECT_EQ(failNothrowAfter, -1);
      ASSERT_NE(restored, nullptr);
      EXPECT_EQ(restored->getBlock()->wordFontId(0, 1), 17);
    }
  }
  {
    HalFile file;
    ASSERT_TRUE(file.open(outputPath.c_str(), "rb"));
    file.limitReadsTo(12);  // Coordinates and header succeed; arena read is short.
    HalFileTest::failNextSeek = true;
    EXPECT_EQ(PageLine::deserialize(file), nullptr);
    EXPECT_TRUE(HalFileTest::failNextSeek);
    HalFileTest::failNextSeek = false;
  }
  std::filesystem::remove(path);
  std::filesystem::remove(outputPath);
}

TEST(SectionBuildAllocation, FailedSlabOrDirectoryAllocationKeepsEarlierPages) {
  sectionCache::BuildPageTable table;
  for (int failure : {0, 1}) {
    failNothrowAfter = failure;
    EXPECT_FALSE(table.tryAppend({1, 0, 0, 0}));
    EXPECT_TRUE(table.empty());
    EXPECT_EQ(failNothrowAfter, -1);
  }

  for (uint32_t page = 0; page < 32; ++page) {
    ASSERT_TRUE(table.tryAppend({page + 1, static_cast<uint16_t>(page), 0, page * 10}));
  }
  for (int failure : {0, 1}) {
    failNothrowAfter = failure;
    EXPECT_FALSE(table.tryAppend({33, 32, 0, 320}));
    EXPECT_EQ(failNothrowAfter, -1);
    ASSERT_EQ(table.size(), 32u);
    EXPECT_EQ(table[0].fileOffset, 1u);
    EXPECT_EQ(table.back().visibleTextOffset, 310u);
  }
  ASSERT_TRUE(table.tryAppend({33, 32, 0, 320}));
  EXPECT_EQ(table[31].fileOffset, 32u);
  EXPECT_EQ(table[32].fileOffset, 33u);
}

TEST(PageRecordAllocation, FailedCacheReadReturnsNoPageAndCanRetry) {
  const auto path = std::filesystem::temp_directory_path() / "crosspoint-page-record-allocation.bin";
  Page original;
  for (int i = 0; i < 257; ++i) {
    ASSERT_TRUE(original.elements.tryPushBack(std::make_unique<PageHorizontalRule>(20, 2, 1, i)));
  }
  ASSERT_TRUE(original.addFootnote("1", "chapter.xhtml#note"));
  ASSERT_EQ(original.addLink("chapter.xhtml#note", 1, 2, 3, 4), Page::LinkResult::Added);
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    ASSERT_TRUE(original.serialize(file));
  }
  // The first two allocations are the Page and its initial element array.
  for (int fail : {0, 1}) {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    failNothrowAfter = fail;
    EXPECT_EQ(Page::deserialize(file), nullptr);
    EXPECT_EQ(failNothrowAfter, -1);
  }
  // After 256 decoded elements, fail growth, then fail each of the two optional lists.
  for (int fail : {259, 260, 261}) {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    failNothrowAfter = fail;
    EXPECT_EQ(Page::deserialize(file), nullptr) << fail;
    EXPECT_EQ(failNothrowAfter, -1);
  }
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    const auto restored = Page::deserialize(file);
    ASSERT_NE(restored, nullptr);
    ASSERT_EQ(restored->elements.size(), 257u);
    EXPECT_EQ(restored->elements.back()->yPos, 256);
    ASSERT_EQ(restored->footnotes.size(), 1u);
    EXPECT_STREQ(restored->footnotes[0].number, "1");
    ASSERT_EQ(restored->links.size(), 1u);
    EXPECT_STREQ(restored->links[0].href, "chapter.xhtml#note");
  }
  std::filesystem::remove(path);
}

TEST(PageRecordAllocation, LinkStorageFailureStopsLayoutWithoutEmittingPartialPage) {
  const auto path = std::filesystem::temp_directory_path() / "crosspoint-page-link-allocation.xhtml";
  {
    std::ofstream html(path);
    html << "<html><body><p>Before <a href='#note'>note</a> after.</p></body></html>";
  }
  GfxRenderer renderer;
  const std::string input = path.string();
  for (bool fail : {true, false}) {
    size_t emitted = 0;
    ChapterHtmlSlimParser parser(
        nullptr, input, renderer, 0, 1.0f, false, 0, 350, 350, false, false,
        [&emitted](std::unique_ptr<Page> page, uint16_t, uint16_t, uint32_t) {
          ++emitted;
          ASSERT_NE(page, nullptr);
          ASSERT_EQ(page->links.size(), 1u);
          EXPECT_STREQ(page->links[0].href, "#note");
        },
        false, "", "", 2);
    if (fail) failArrayBytes = sizeof(PageLink);
    EXPECT_EQ(parser.parseAndBuildPages(), !fail);
    EXPECT_EQ(parser.hadLayoutOom(), fail);
    EXPECT_EQ(emitted, fail ? 0u : 1u);
    EXPECT_EQ(failArrayBytes, 0u);
    failArrayBytes = 0;
  }
  std::filesystem::remove(path);
}

TEST(PublisherExactContext, AllocationFailureStopsLayoutBeforePublishing) {
  const auto path = std::filesystem::temp_directory_path() / "crosspoint-publisher-exact-oom.xhtml";
  {
    std::ofstream html(path);
    html << "<html><body><div><p>Text.</p></div></body></html>";
  }
  CssParser css("unused");
  css.enablePublisherFontCollection();
  std::string source = "div p{font-weight:bold}";
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& text = *static_cast<std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(text.data()), text.size());
  };
  ASSERT_EQ(css.loadFromChunks(producer, &source), CssParser::ParseResult::Complete);
  GfxRenderer renderer;
  const std::string input = path.string();
  for (int failure : {0, 1, 2}) {
    size_t emitted = 0;
    ChapterHtmlSlimParser parser(nullptr, input, renderer, 0, 1.0f, false, 0, 350, 350, false, false,
                                 [&emitted](std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t) { ++emitted; },
                                 true, "", "", 0, {}, nullptr, &css);
    parser.enablePublisherExactContext();
    ASSERT_TRUE(parser.beginParse());
    if (failure == 0) failNothrowAfter = 0; // Exact stack object.
    if (failure == 1) failArrayBytes = 256; // First owned ancestor buffer.
    const auto status = parser.parseStep();
    EXPECT_EQ(status, failure == 2 ? ChapterHtmlSlimParser::ParseStatus::Done
                                   : ChapterHtmlSlimParser::ParseStatus::Error);
    EXPECT_EQ(parser.hadLayoutOom(), failure != 2);
    EXPECT_EQ(emitted, 0u);
    failNothrowAfter = -1;
    failArrayBytes = 0;
    parser.abortParse();
  }
  std::filesystem::remove(path);
}

TEST(PublisherExactContext, NestedDepthFailureLeavesNormalReadingPathUnchanged) {
  const auto path = std::filesystem::temp_directory_path() / "crosspoint-publisher-exact-depth.xhtml";
  {
    std::ofstream html(path);
    for (int i = 0; i < 17; ++i) html << "<div>";
    html << "<p>Text.</p>";
    for (int i = 0; i < 17; ++i) html << "</div>";
  }
  CssParser css("unused");
  std::string source = "div p{font-weight:bold}";
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& text = *static_cast<std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(text.data()), text.size());
  };
  ASSERT_EQ(css.loadFromChunks(producer, &source), CssParser::ParseResult::Complete);
  GfxRenderer renderer;
  const std::string input = path.string();
  for (bool exact : {false, true}) {
    size_t emitted = 0;
    ChapterHtmlSlimParser parser(nullptr, input, renderer, 0, 1.0f, false, 0, 350, 350, false, false,
                                 [&emitted](std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t) { ++emitted; },
                                 true, "", "", 0, {}, nullptr, &css);
    if (exact) parser.enablePublisherExactContext();
    EXPECT_EQ(parser.parseAndBuildPages(), !exact);
    EXPECT_EQ(parser.hadLayoutOom(), exact);
    EXPECT_EQ(emitted, exact ? 0u : 1u);
  }
  std::filesystem::remove(path);
}
