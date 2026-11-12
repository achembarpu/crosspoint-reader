#include <Epub/blocks/TextBlock.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {
TEST(TextBlockPrewarm, PlainLinesKeepDrawOrderStylesAndDirectionsWithoutBaselineLookup) {
  for (bool paragraphRtl : {false, true}) {
    for (int blockFont : {0, 5}) {
      const std::vector<std::string> words = {"Alpha", "fi", "123", "אבג", "more"};
      const std::vector<int16_t> positions = {0, 32, 48, 64, 96};
      const std::vector<EpdFontFamily::Style> styles = {EpdFontFamily::REGULAR, EpdFontFamily::BOLD,
                                                        EpdFontFamily::REGULAR, EpdFontFamily::ITALIC,
                                                        EpdFontFamily::SUP};
      BlockStyle style;
      style.isRtl = paragraphRtl;
      style.characterSpacing = 1;
      style.fontId = blockFont;  // An unavailable font falls back to section font 0.
      TextBlock line(words, positions, styles, {}, {}, style);
      ASSERT_TRUE(line.valid());
      GfxRenderer normal, scan;
      scan.fontCacheScanning = true;
      line.render(normal, 0, 100, 20);
      line.render(scan, 0, 100, 20);
      ASSERT_EQ(normal.textDraws.size(), words.size());
      ASSERT_EQ(scan.textDraws.size(), words.size());
      for (size_t i = 0; i < words.size(); ++i) {
        EXPECT_EQ(scan.textDraws[i].text, normal.textDraws[i].text);
        EXPECT_EQ(scan.textDraws[i].style, normal.textDraws[i].style);
        EXPECT_EQ(scan.textDraws[i].direction, normal.textDraws[i].direction);
        EXPECT_EQ(scan.textDraws[i].fontId, normal.textDraws[i].fontId);
        EXPECT_EQ(scan.textDraws[i].tracking, normal.textDraws[i].tracking);
      }
      EXPECT_EQ(scan.fontAscenderCalls, blockFont == 0 ? 0u : 1u);
    }
  }
}

TEST(TextBlockPrewarm, MissingVariantRetainsTheGeneralPathRetry) {
  const std::vector<std::string> words = {"plain", "text"};
  const std::vector<int16_t> positions = {0, 40};
  const std::vector<EpdFontFamily::Style> styles(words.size(), EpdFontFamily::REGULAR);
  BlockStyle style;
  style.fontId = 5;
  TextBlock line(words, positions, styles, {}, {}, style);
  GfxRenderer scan;
  scan.fontCacheScanning = true;
  struct State {
    GfxRenderer* renderer;
    int attempts = 0;
  } state{&scan};
  scan.setFontVariantProvider({&state, nullptr, [](void* ctx, int fontId) {
                                 auto& state = *static_cast<State*>(ctx);
                                 if (++state.attempts == 1) return false;
                                 state.renderer->fontMap.emplace(fontId, EpdFontFamily(12, nullptr));
                                 return true;
                               }});
  line.render(scan, 0, 100, 20);
  EXPECT_EQ(state.attempts, 2);
  EXPECT_EQ(scan.fontMap.count(5), 1u);
  EXPECT_EQ(scan.fontAscenderCalls, 1u);
  ASSERT_EQ(scan.textDraws.size(), words.size());
  EXPECT_EQ(scan.textDraws[0].fontId, 0);
  EXPECT_EQ(scan.textDraws[1].fontId, 0);
}

TEST(TextBlockPrewarm, FocusAndPerWordFontsKeepTheGeneralScanPath) {
  const std::vector<std::string> words = {"focus", "plain"};
  const std::vector<int16_t> positions = {0, 48};
  const std::vector<EpdFontFamily::Style> styles(words.size(), EpdFontFamily::REGULAR);
  TextBlock line(words, positions, styles, {2, 0}, {16, 0});
  const int32_t fonts[TextBlock::MAX_WORD_FONTS] = {2, 0, 0};
  const uint8_t slots[] = {1 | TextBlock::SMALL_CAPS_SLOT_FLAG, 0};
  ASSERT_TRUE(line.setWordFonts(slots, fonts));
  GfxRenderer scan;
  scan.fontCacheScanning = true;
  line.render(scan, 0, 100, 20);
  ASSERT_EQ(scan.textDraws.size(), 3);
  EXPECT_EQ(scan.textDraws[0].text, "fo");
  EXPECT_EQ(scan.textDraws[1].text, "cus");
  EXPECT_EQ(scan.textDraws[2].text, "plain");
  EXPECT_EQ(scan.textDraws[0].style & EpdFontFamily::BOLD, EpdFontFamily::BOLD);
  EXPECT_EQ(scan.textDraws[0].style & EpdFontFamily::SMALL_CAPS, EpdFontFamily::SMALL_CAPS);
  EXPECT_GT(scan.fontAscenderCalls, 0);
}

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
