#include <Epub/Page.h>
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
  // Fail the combined object and its text arena, then retry in the old order.
  for (int failure : {-1, 0, 1}) {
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
    failNothrowAfter = 1;
    HalFileTest::failNextSeek = true;
    EXPECT_EQ(PageLine::deserialize(file), nullptr);
    EXPECT_EQ(failNothrowAfter, -1);
    EXPECT_FALSE(HalFileTest::failNextSeek);
  }
  // A sized-font table fails after the complete header, arena, ruby and style.
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    HalFileTest::failNextSeek = true;
    EXPECT_EQ(PageLine::deserialize(file), nullptr);
    EXPECT_FALSE(HalFileTest::failNextSeek);
  }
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
    HalFile file;
    ASSERT_TRUE(file.open(outputPath.c_str(), "rb"));
    failNothrowAfter = 2;
    auto restored = PageLine::deserialize(file);
    EXPECT_EQ(failNothrowAfter, -1);
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->getBlock()->wordFontId(0, 1), 17);
  }
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    file.limitReadsTo(12);  // Coordinates and header succeed; arena read is short.
    HalFileTest::failNextSeek = true;
    EXPECT_EQ(PageLine::deserialize(file), nullptr);
    EXPECT_TRUE(HalFileTest::failNextSeek);
    HalFileTest::failNextSeek = false;
  }
  std::filesystem::remove(path);
  std::filesystem::remove(outputPath);
}

TEST(PageLineAllocation, RejectsShortStyleInFinalRubyFreeBatch) {
  const auto path = std::filesystem::temp_directory_path() / "crosspoint-ruby-free-line-tail.bin";
  const std::vector<std::string> words(17, "a");
  const std::vector<int16_t> positions(words.size(), 1);
  const std::vector<EpdFontFamily::Style> styles(words.size(), EpdFontFamily::REGULAR);
  auto block = std::make_unique<TextBlock>(words, positions, styles, std::vector<uint8_t>{}, std::vector<uint16_t>{},
                                           BlockStyle{});
  ASSERT_TRUE(block->valid());
  PageLine original(std::move(block), 3, 7);
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    ASSERT_TRUE(original.serialize(file));
  }
  const auto lineBytes = std::filesystem::file_size(path);
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    auto restored = PageLine::deserialize(file);
    ASSERT_NE(restored, nullptr);
    EXPECT_FALSE(restored->getBlock()->hasRuby());
    EXPECT_STREQ(restored->getBlock()->wordText(16), "a");
    EXPECT_EQ(file.position(), lineBytes);
  }
  std::filesystem::resize_file(path, lineBytes - 1);
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "rb"));
    HalFileTest::failNextSeek = true;
    EXPECT_EQ(PageLine::deserialize(file), nullptr);
    EXPECT_TRUE(HalFileTest::failNextSeek);
    HalFileTest::failNextSeek = false;
  }
  std::filesystem::remove(path);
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
