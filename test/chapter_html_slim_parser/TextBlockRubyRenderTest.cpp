#include <Epub/blocks/TextBlock.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {
TEST(TextBlockRubyRender, EmptyAnnotationVectorsRemainRubyFree) {
  const std::vector<std::string> words = {"one", "two", "three"};
  const std::vector<int16_t> positions = {0, 32, 64};
  const std::vector<EpdFontFamily::Style> styles(words.size(), EpdFontFamily::REGULAR);
  TextBlock empty(words, positions, styles, {}, {}, BlockStyle{}, {"", "", ""});
  EXPECT_TRUE(empty.getRubyTexts().empty());
  EXPECT_FALSE(empty.hasRuby());
  EXPECT_EQ(empty.getRubyShift(12), 0);

  TextBlock annotated(words, positions, styles, {}, {}, BlockStyle{}, {"", "", "あ"});
  EXPECT_TRUE(annotated.hasRuby());
  EXPECT_EQ(annotated.getRubyShift(12), 6);
}

TextBlock makeSparseRubyLine() {
  const std::vector<std::string> words = {"A", "beta", "C", "D", "E"};
  const std::vector<int16_t> positions = {0, 10, 54, 64, 80};
  const std::vector<EpdFontFamily::Style> styles = {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR,
                                                    EpdFontFamily::REGULAR, EpdFontFamily::RUBY_CONTINUE,
                                                    EpdFontFamily::REGULAR};
  // A follower's stray text is ignored; later annotations still keep their index.
  const std::vector<std::string> ruby = {"あいう", "", "あい", "ignored", "え"};
  return TextBlock(words, positions, styles, {}, {}, BlockStyle{}, ruby);
}

TEST(TextBlockRubyRender, SparseGroupsKeepDrawOrderAndPositions) {
  auto line = makeSparseRubyLine();
  ASSERT_TRUE(line.valid());
  GfxRenderer renderer;
  line.render(renderer, 0, 100, 20);
  const std::vector<std::string> text = {"A", "あいう", "beta", "C", "あ", "い", "D", "E", "え"};
  const std::vector<int> positions = {100, 92, 110, 154, 154, 164, 164, 180, 180};
  ASSERT_EQ(renderer.textDraws.size(), text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    EXPECT_EQ(renderer.textDraws[i].text, text[i]) << i;
    EXPECT_EQ(renderer.textDraws[i].x, positions[i]) << i;
    EXPECT_EQ((renderer.textDraws[i].style & EpdFontFamily::SUP) != 0, i == 1 || i == 4 || i == 5 || i == 8) << i;
  }
}

TEST(TextBlockRubyRender, FontPrewarmStillScansEveryAnnotation) {
  auto line = makeSparseRubyLine();
  ASSERT_TRUE(line.valid());
  GfxRenderer renderer;
  renderer.fontCacheScanning = true;
  line.render(renderer, 0, 100, 20);
  const std::vector<std::string> text = {"A", "あいう", "beta", "C", "あい", "D", "E", "え"};
  ASSERT_EQ(renderer.textDraws.size(), text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    EXPECT_EQ(renderer.textDraws[i].text, text[i]) << i;
    if (i == 1 || i == 4 || i == 7) EXPECT_EQ(renderer.textDraws[i].x, 0);
  }
}

TEST(TextBlockRubyRender, RightToLeftRubyRetainsTokenOrderAndPositions) {
  const std::vector<std::string> words = {"אבגדה", "C"};
  const std::vector<int16_t> positions = {0, 50};
  const std::vector<EpdFontFamily::Style> styles(2, EpdFontFamily::REGULAR);
  TextBlock line(words, positions, styles, {}, {}, BlockStyle{}, {"あい", "かなき"});
  ASSERT_TRUE(line.valid());
  GfxRenderer renderer;
  line.render(renderer, 0, 100, 20);
  const std::vector<std::string> text = {"אבגדה", "い", "あ", "C", "かなき"};
  const std::vector<int> positionsDrawn = {100, 104, 128, 150, 142};
  ASSERT_EQ(renderer.textDraws.size(), text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    EXPECT_EQ(renderer.textDraws[i].text, text[i]) << i;
    EXPECT_EQ(renderer.textDraws[i].x, positionsDrawn[i]) << i;
    EXPECT_EQ(renderer.textDraws[i].direction, i < 3 ? BidiUtils::BidiBaseDir::RTL : BidiUtils::BidiBaseDir::LTR) << i;
  }
}
}  // namespace
