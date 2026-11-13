#include <Epub/Page.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>

namespace {
int failNothrowAfter = -1;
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
  auto block = std::make_unique<TextBlock>(words, positions, styles, std::vector<uint8_t>{},
                                           std::vector<uint16_t>{}, BlockStyle{}, ruby);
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
    auto sizedBlock = std::make_unique<TextBlock>(words, positions, styles, std::vector<uint8_t>{},
                                                   std::vector<uint16_t>{});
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
