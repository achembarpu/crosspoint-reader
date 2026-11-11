#include <Epub/ParsedText.h>
#include <Epub/blocks/TextBlock.h>
#include <GfxRenderer.h>
#include <MiniBidi/BidiUtils.h>
#include <gtest/gtest.h>

#include <algorithm>

TEST(FocusReading, PreservesLetterOrderAndRunPlacement) {
  for (const bool rtlParagraph : {false, true}) {
    for (const int8_t tracking : {0, 2}) {
      for (const bool focus : {false, true}) {
        for (const auto style : {EpdFontFamily::REGULAR, EpdFontFamily::ITALIC, EpdFontFamily::BOLD}) {
          for (const char* word : {"שלום", "בראשית", "התלמידים", "reading", "١٢٣٤"}) {
            SCOPED_TRACE(word);
            GfxRenderer renderer;
            renderer.boldGlyphAdvance = 11;
            BlockStyle blockStyle;
            blockStyle.isRtl = rtlParagraph;
            blockStyle.directionDefined = true;
            blockStyle.characterSpacing = tracking;
            ParsedText text(false, focus, blockStyle, 0);
            text.addWord(word, style);
            text.layoutAndExtractLines(
                renderer, 0, 400, [&](auto block, auto) { block->render(renderer, 0, 0, 0); }, true, tracking);
            ASSERT_FALSE(renderer.textDraws.empty());
            std::sort(renderer.textDraws.begin(), renderer.textDraws.end(),
                      [](const auto& a, const auto& b) { return a.x < b.x; });
            std::string actual;
            int nextX = renderer.textDraws.front().x;
            for (const auto& draw : renderer.textDraws) {
              EXPECT_EQ(draw.x, nextX);
              nextX += renderer.getTextAdvanceX(0, draw.text.c_str(), draw.style, tracking) + tracking;
              std::string visual;
              ASSERT_TRUE(BidiUtils::applyBidiVisual(draw.text.c_str(), visual, static_cast<int>(draw.direction)));
              actual += visual;
            }
            std::string expected;
            ASSERT_TRUE(BidiUtils::applyBidiVisual(word, expected));
            EXPECT_EQ(actual, expected);
            if (focus && style != EpdFontFamily::BOLD) {
              ASSERT_EQ(renderer.textDraws.size(), 2u);
              const bool rtlWord = BidiUtils::startsWithRtl(word);
              EXPECT_TRUE(renderer.textDraws[rtlWord ? 1 : 0].style & EpdFontFamily::BOLD);
              EXPECT_FALSE(renderer.textDraws[rtlWord ? 0 : 1].style & EpdFontFamily::BOLD);
              if (style == EpdFontFamily::ITALIC) {
                for (const auto& draw : renderer.textDraws) EXPECT_TRUE(draw.style & EpdFontFamily::ITALIC);
              }
            }
          }
        }
      }
    }
  }
}

TEST(FocusReading, AlternatingSegmentsKeepNfcSourceRangesAndEmphasis) {
  GfxRenderer renderer;
  ParsedText text(false, true);
  text.addWord("ab!cafe\xCC\x81?xyz—p", EpdFontFamily::REGULAR, false, false, 100);
  const std::vector<std::string> expected = {"ab", "!", "café", "?", "xyz", "—", "p"};
  const uint32_t starts[] = {100, 102, 103, 108, 109, 112, 113};
  const uint32_t ends[] = {102, 103, 108, 109, 112, 113, 114};
  const uint8_t boundaries[] = {1, 0, 1, 0, 1, 0, 0};
  size_t count = 0;
  text.layoutAndExtractLines(renderer, 0, 600, [&](std::unique_ptr<TextBlock> block, auto) {
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      ASSERT_LT(count, expected.size());
      EXPECT_EQ(block->wordText(i), expected[count]);
      EXPECT_EQ(block->wordSourceRange(i).start, starts[count]);
      EXPECT_EQ(block->wordSourceRange(i).end, ends[count]);
      EXPECT_EQ(block->focusBoundary(i), boundaries[count]);
      if (count == expected.size() - 1) EXPECT_TRUE(block->wordStyle(i) & EpdFontFamily::BOLD);
      ++count;
    }
  });
  EXPECT_EQ(count, expected.size());
}

TEST(FocusReading, HandlesEmptyPunctuationAndLongWords) {
  std::string alternating;
  for (int i = 0; i < 100; ++i) alternating += "a!";
  const std::vector<std::pair<std::string, size_t>> cases = {
      {"", 0}, {"!?123", 1}, {std::string(180, 'a'), 1}, {alternating, 200}};
  for (const auto& [word, expectedTokens] : cases) {
    SCOPED_TRACE(word);
    GfxRenderer renderer;
    ParsedText text(false, true);
    text.addWord(word, EpdFontFamily::REGULAR, false, false, 100);
    std::string actual;
    size_t tokens = 0;
    uint32_t previousEnd = 100;
    text.layoutAndExtractLines(renderer, 0, 4000, [&](std::unique_ptr<TextBlock> block, auto) {
      for (uint16_t i = 0; i < block->wordCount(); ++i) {
        actual += block->wordText(i);
        EXPECT_EQ(block->wordSourceRange(i).start, previousEnd);
        previousEnd = block->wordSourceRange(i).end;
        if (word == "!?123") EXPECT_EQ(block->focusBoundary(i), 0);
        ++tokens;
      }
    });
    EXPECT_EQ(actual, word);
    EXPECT_EQ(tokens, expectedTokens);
    EXPECT_EQ(previousEnd, 100 + word.size());
  }
}
