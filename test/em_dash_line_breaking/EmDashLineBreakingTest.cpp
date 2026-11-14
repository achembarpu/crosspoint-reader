#include <Epub/ParsedText.h>
#include <Epub/blocks/TextBlock.h>
#include <Epub/hyphenation/Hyphenator.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

struct Line {
  std::vector<std::string> words;
  std::vector<int16_t> xpos;
};

// Fixture metrics (stub renderer): every glyph is 8 px wide and a space is 4 px.
std::vector<Line> layout(const std::vector<const char*>& words, const bool hyphenation, const uint16_t width) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(hyphenation, false, style, 0);
  for (const char* word : words) text.addWord(word, EpdFontFamily::REGULAR);
  std::vector<Line> lines;
  text.layoutAndExtractLines(renderer, 0, width, [&](std::unique_ptr<TextBlock> block, auto) {
    auto& line = lines.emplace_back();
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      line.words.emplace_back(block->wordText(i));
      line.xpos.push_back(block->wordXpos(i));
    }
  });
  return lines;
}

std::vector<std::vector<std::string>> wordsOf(const std::vector<Line>& lines) {
  std::vector<std::vector<std::string>> result;
  result.reserve(lines.size());
  for (const auto& line : lines) result.push_back(line.words);
  return result;
}

}  // namespace

TEST(EmDashLineBreaking, HyphenationOffSplitsAcrossLines) {
  // "foo—" is 4 chars * 8 px = 32 px, fits in 40 px.
  // "bar" is 3 chars * 8 px = 24 px. Total "foo—bar" is 56 px, which exceeds 40 px.
  const auto lines = layout({"foo—bar"}, /*hyphenation=*/false, 40);
  const std::vector<std::vector<std::string>> expected{{"foo—"}, {"bar"}};
  EXPECT_EQ(wordsOf(lines), expected);
}

TEST(EmDashLineBreaking, HyphenationOffKeepsTogetherOnSameLineWithoutGap) {
  // 80 px fits "foo—" (32 px) and "bar" (24 px).
  const auto lines = layout({"foo—bar"}, /*hyphenation=*/false, 80);
  const std::vector<std::vector<std::string>> expected{{"foo—", "bar"}};
  ASSERT_EQ(wordsOf(lines), expected);
  // "bar" attaches directly to "foo—" with kerning 0, so xpos is exactly 0 and 32.
  EXPECT_EQ(lines[0].xpos, (std::vector<int16_t>{0, 32}));
}

TEST(EmDashLineBreaking, MultiEmDashStaysTogether) {
  // "foo——" is 5 chars * 8 px = 40 px. Width 45 fits "foo——", but not "bar".
  const auto lines = layout({"foo——bar"}, /*hyphenation=*/false, 45);
  const std::vector<std::vector<std::string>> expected{{"foo——"}, {"bar"}};
  EXPECT_EQ(wordsOf(lines), expected);
}

TEST(EmDashLineBreaking, MultipleEmDashesInWordCanBreakAtEitherDash) {
  // "foo—" (32 px), "bar—" (32 px), "baz" (24 px). Width 40 px.
  const auto lines = layout({"foo—bar—baz"}, /*hyphenation=*/false, 40);
  const std::vector<std::vector<std::string>> expected{{"foo—"}, {"bar—"}, {"baz"}};
  EXPECT_EQ(wordsOf(lines), expected);
}

TEST(EmDashLineBreaking, HyphenationOnSplitsWithoutInsertedHyphen) {
  const auto lines = layout({"foo—bar"}, /*hyphenation=*/true, 40);
  const std::vector<std::vector<std::string>> expected{{"foo—"}, {"bar"}};
  EXPECT_EQ(wordsOf(lines), expected);
}

TEST(EmDashLineBreaking, MixedCjkAndLatinSplitsAtDash) {
  // "漢" (8 px), "字—" (16 px), "bar" (24 px). Width 30 px fits "漢字—" (24 px), but not "bar".
  const auto lines = layout({"漢字—bar"}, /*hyphenation=*/false, 30);
  const std::vector<std::vector<std::string>> expected{{"漢", "字—"}, {"bar"}};
  EXPECT_EQ(wordsOf(lines), expected);
}

TEST(EmDashLineBreaking, MixedLatinAndCjkSplitsAtDash) {
  // "foo—" (32 px), "漢" (8 px), "字" (8 px). Width 35 px fits "foo—", but wraps CJK text.
  const auto lines = layout({"foo—漢字"}, /*hyphenation=*/false, 35);
  const std::vector<std::vector<std::string>> expected{{"foo—"}, {"漢", "字"}};
  EXPECT_EQ(wordsOf(lines), expected);
}

TEST(EmDashLineBreaking, MixedCjkMultiEmDashStaysTogether) {
  // "漢" (8 px), "字——" (24 px), "bar" (24 px). Width 35 px fits "漢字——", but wraps "bar".
  const auto lines = layout({"漢字——bar"}, /*hyphenation=*/false, 35);
  const std::vector<std::vector<std::string>> expected{{"漢", "字——"}, {"bar"}};
  EXPECT_EQ(wordsOf(lines), expected);
}

TEST(Hyphenation, EmergencyWrapRespectsTheSingleSettingForEachJustification) {
  Hyphenator::setPreferredLanguage("en");
  for (const auto alignment : {CssTextAlign::Justify, CssTextAlign::BalancedSpacing}) {
    for (const bool enabled : {false, true}) {
      GfxRenderer renderer;
      BlockStyle style;
      style.alignment = alignment;
      style.textIndentDefined = true;
      ParsedText text(enabled, false, style, 0);
      text.addWord("extraordinary", EpdFontFamily::REGULAR);
      std::string combined;
      size_t lineCount = 0;
      bool insertedHyphen = false;
      text.layoutAndExtractLines(renderer, 0, 48, [&](std::unique_ptr<TextBlock> line, auto) {
        ++lineCount;
        for (uint16_t i = 0; i < line->wordCount(); ++i) {
          std::string word{line->wordText(i)};
          if (line->wordHasDiscretionaryHyphen(i)) {
            insertedHyphen = true;
            ASSERT_FALSE(word.empty());
            ASSERT_EQ(word.back(), '-');
            word.pop_back();
          }
          EXPECT_EQ(word.find('-'), std::string::npos);
          combined += word;
        }
      });
      EXPECT_GT(lineCount, 1u);
      EXPECT_EQ(insertedHyphen, enabled);
      EXPECT_EQ(combined, "extraordinary");
    }
  }
}

TEST(Hyphenation, KeepsHeadingWordsWholeWhenTheyFitOnTheNextLine) {
  Hyphenator::setPreferredLanguage("en");
  for (const bool heading : {false, true}) {
    GfxRenderer renderer;
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.keepWithNext = heading;
    ParsedText text(true, false, style, 0);
    for (const char* word : {"The", "Reading", "Sample"}) text.addWord(word, EpdFontFamily::REGULAR);
    std::vector<Line> lines;
    text.layoutAndExtractLines(renderer, 0, 120, [&](std::unique_ptr<TextBlock> line, auto) {
      auto& current = lines.emplace_back();
      for (uint16_t i = 0; i < line->wordCount(); ++i) current.words.emplace_back(line->wordText(i));
    });
    ASSERT_EQ(lines.size(), 2u);
    if (heading) {
      EXPECT_EQ(lines[0].words, (std::vector<std::string>{"The", "Reading"}));
      EXPECT_EQ(lines[1].words, (std::vector<std::string>{"Sample"}));
    } else {
      ASSERT_EQ(lines[0].words.size(), 3u);
      EXPECT_EQ(lines[0].words.back(), "Sam-");
    }
  }
}

TEST(PartialLineLayout, WiderRemainderDoesNotKeepSpeculativeHyphens) {
  Hyphenator::setPreferredLanguage("en");
  for (const bool hyphenation : {false, true}) {
    for (const bool includeLastLine : {false, true}) {
      for (const size_t limit : {0u, 1u, 3u}) {
        SCOPED_TRACE(::testing::Message() << hyphenation << ", " << includeLastLine << ", " << limit);
        GfxRenderer renderer;
        ParsedText text(hyphenation, false, BlockStyle{}, 0);
        for (const char* word : {"nd",  "as",    "Jesus", "times",  "it",  "had", "laid",  "hold",  "him", "and",  "he",
                                 "was", "bound", "with",  "chains", "but", "he",  "would", "break", "the", "bonds"}) {
          text.addWord(word, EpdFontFamily::REGULAR);
        }
        const char* lastWord = hyphenation ? "asunder." : "abcdefghijklmnopqrstuvwxyz";
        text.addWord(lastWord, EpdFontFamily::REGULAR);
        size_t narrowLines = 0;
        text.layoutAndExtractLines(
            renderer, 0, 203,
            [&](std::unique_ptr<TextBlock>, auto) {
              ++narrowLines;
              EXPECT_EQ(text.linesAfterCurrentLine(), -1);
            },
            includeLastLine, 0, 100, limit);
        EXPECT_EQ(narrowLines, limit);

        std::vector<std::string> remainingWords;
        text.layoutAndExtractLines(renderer, 0, 240, [&](std::unique_ptr<TextBlock> block, auto) {
          for (uint16_t i = 0; i < block->wordCount(); ++i) {
            if (block->wordHasDiscretionaryHyphen(i)) {
              EXPECT_EQ(i + 1, block->wordCount());
            }
            remainingWords.emplace_back(block->wordText(i));
          }
        });
        EXPECT_NE(std::find(remainingWords.begin(), remainingWords.end(), lastWord), remainingWords.end());
        EXPECT_TRUE(text.isEmpty());
      }
    }
  }
}

TEST(PartialLineLayout, HoldsTheParagraphLastLineUntilItIsComplete) {
  GfxRenderer renderer;
  ParsedText text(true, false, BlockStyle{}, 0);
  for (const char* word : {"one", "two", "three"}) text.addWord(word, EpdFontFamily::REGULAR);
  size_t lines = 0;
  const auto collect = [&](std::unique_ptr<TextBlock>, auto) { ++lines; };
  text.layoutAndExtractLines(renderer, 0, 60, collect, false, 0, 100, 1);
  EXPECT_EQ(lines, 1u);
  text.layoutAndExtractLines(renderer, 0, 200, collect, false, 0, 100, 3);
  EXPECT_EQ(lines, 1u);
  text.layoutAndExtractLines(renderer, 0, 200, collect);
  EXPECT_EQ(lines, 2u);
  EXPECT_TRUE(text.isEmpty());
}

TEST(PartialLineLayout, LastEmittedLineStillJustifiesWhenMoreTextRemains) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    ParsedText text(hyphenation, false, BlockStyle{}, 0);
    for (const char* word : {"one", "two", "three"}) text.addWord(word, EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(
        renderer, 0, 80,
        [&](std::unique_ptr<TextBlock> line, auto) {
          ASSERT_EQ(line->wordCount(), 2);
          EXPECT_EQ(line->wordXpos(1), 56);  // The second word ends at the right margin.
        },
        true, 0, 100, 1);
  }
}

TEST(Justification, FillsSparseAndNearlyFullLines) {
  for (const bool hyphenation : {false, true}) {
    for (const uint16_t width : {uint16_t{56}, uint16_t{80}}) {
      GfxRenderer renderer;
      BlockStyle style;
      style.alignment = CssTextAlign::Justify;
      style.textIndentDefined = true;
      ParsedText text(hyphenation, false, style, 0);
      for (const char* word : {"one", "two", "three"}) text.addWord(word, EpdFontFamily::REGULAR);
      text.layoutAndExtractLines(
          renderer, 0, width,
          [&](std::unique_ptr<TextBlock> line, auto) {
            ASSERT_EQ(line->wordCount(), 2);
            EXPECT_EQ(line->wordXpos(0), 0);
            EXPECT_EQ(line->wordXpos(1), width - 24);
          },
          true, 0, 100, 1);
    }
  }
}

TEST(Justification, DistributesRemainderPixelsAndLeavesLastLineNatural) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    BlockStyle style;
    style.alignment = CssTextAlign::Justify;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    for (const char* word : {"a", "b", "c", "longword"}) text.addWord(word, EpdFontFamily::REGULAR);
    std::vector<Line> lines;
    text.layoutAndExtractLines(renderer, 0, 49, [&](std::unique_ptr<TextBlock> line, auto) {
      auto& current = lines.emplace_back();
      for (uint16_t i = 0; i < line->wordCount(); ++i) {
        current.words.emplace_back(line->wordText(i));
        current.xpos.push_back(line->wordXpos(i));
      }
    });
    ASSERT_GE(lines.size(), 2u);
    ASSERT_EQ(lines[0].words, (std::vector<std::string>{"a", "b", "c"}));
    EXPECT_EQ(lines[0].xpos.back() + 8, 49);
    EXPECT_LE(std::abs((lines[0].xpos[1] - lines[0].xpos[0]) - (lines[0].xpos[2] - lines[0].xpos[1])), 1);
  }

  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText lastLine(false, false, style, 0);
  lastLine.addWord("a", EpdFontFamily::REGULAR);
  lastLine.addWord("b", EpdFontFamily::REGULAR);
  lastLine.layoutAndExtractLines(renderer, 0, 49, [&](std::unique_ptr<TextBlock> line, auto) {
    ASSERT_EQ(line->wordCount(), 2);
    EXPECT_EQ(line->wordXpos(1), 12);  // 8 px glyph plus natural 4 px space.
  });
}

TEST(Justification, DistributesRemainderPixelsInRtlText) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.isRtl = true;
  style.textIndentDefined = true;
  ParsedText text(false, false, style, 0);
  for (const char* word : {"א", "ב", "ג", "ארוךארוך"}) text.addWord(word, EpdFontFamily::REGULAR);
  text.layoutAndExtractLines(
      renderer, 0, 49,
      [&](std::unique_ptr<TextBlock> line, auto) {
        ASSERT_EQ(line->wordCount(), 3);
        const auto left = std::min({line->wordXpos(0), line->wordXpos(1), line->wordXpos(2)});
        const auto right = std::max({line->wordXpos(0), line->wordXpos(1), line->wordXpos(2)}) + 8;
        EXPECT_EQ(left, 0);
        EXPECT_EQ(right, 49);
      },
      true, 0, 100, 1);
}

TEST(Justification, LongSparseParagraphDoesNotSaturateLineCosts) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(false, false, style, 0);
  text.addWord("a", EpdFontFamily::REGULAR);
  text.addWord("b", EpdFontFamily::REGULAR);
  const std::string wideWord(99, 'w');  // 792 px, leaving no room for a second word.
  text.addWord(wideWord.c_str(), EpdFontFamily::REGULAR);
  for (int i = 0; i < 220; ++i) {
    text.addWord("a", EpdFontFamily::REGULAR);
    text.addWord(wideWord.c_str(), EpdFontFamily::REGULAR);
  }
  bool sawFirstLine = false;
  text.layoutAndExtractLines(renderer, 0, 800, [&](std::unique_ptr<TextBlock> line, auto) {
    if (sawFirstLine) return;
    sawFirstLine = true;
    ASSERT_EQ(line->wordCount(), 2);
    EXPECT_STREQ(line->wordText(0), "a");
    EXPECT_STREQ(line->wordText(1), "b");
  });
  EXPECT_TRUE(sawFirstLine);
}

TEST(Justification, BalancedOptionLimitsExpansionInBothLineBreakers) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    BlockStyle style;
    style.alignment = CssTextAlign::BalancedSpacing;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    for (const char* word : {"one", "two", "three"}) text.addWord(word, EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(
        renderer, 0, 80,
        [&](std::unique_ptr<TextBlock> line, auto) {
          ASSERT_EQ(line->wordCount(), 2);
          EXPECT_EQ(line->wordXpos(0), 0);
          EXPECT_EQ(line->wordXpos(1), 31);  // 4 px natural space, at most 3 px expansion
        },
        true, 0, 100, 1);
  }
}

TEST(Justification, ChoosesBreaksThatReduceWideGapsAndRaggedEdges) {
  const auto lines =
      layout({"a", "b", "c", "dd", "ee", "ff", "gg", "hh", "iiiii", "jj", "kkkkkk", "lllllll", "mmm"}, false, 160);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(lines[0].words.size(), 7u);
  EXPECT_EQ(lines[1].words.size(), 4u);
  EXPECT_EQ(lines[2].words.size(), 2u);
}

TEST(Justification, BalancedOptionAvoidsVeryShortLastLines) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::BalancedSpacing;
  style.textIndentDefined = true;
  ParsedText text(false, false, style, 0);
  for (const char* word : {"aaa", "bbbbb", "c", "d", "e", "fffff", "gg"}) {
    text.addWord(word, EpdFontFamily::REGULAR);
  }
  std::vector<size_t> lineSizes;
  text.layoutAndExtractLines(renderer, 0, 160,
                             [&](std::unique_ptr<TextBlock> line, auto) { lineSizes.push_back(line->wordCount()); });
  EXPECT_EQ(lineSizes, (std::vector<size_t>{5, 2}));
}

TEST(Alignment, RaggedTextAvoidsSingleWordFinalLineWithoutStretchingGaps) {
  for (const auto alignment : {CssTextAlign::Left, CssTextAlign::Right}) {
    GfxRenderer renderer;
    BlockStyle style;
    style.alignment = alignment;
    style.textIndentDefined = true;
    ParsedText text(false, false, style, 0);
    for (const char* word : {"aaaaa", "bbbbbb", "ccccccc", "dddddd", "eeeeee", "fff", "g", "hhhh"}) {
      text.addWord(word, EpdFontFamily::REGULAR);
    }
    std::vector<size_t> lineSizes;
    text.layoutAndExtractLines(renderer, 0, 160, [&](std::unique_ptr<TextBlock> line, auto) {
      lineSizes.push_back(line->wordCount());
      for (size_t i = 1; i < line->wordCount(); ++i) {
        const int naturalAdvance = static_cast<int>(std::strlen(line->wordText(i - 1))) * 8 + 4;
        EXPECT_EQ(line->wordXpos(i) - line->wordXpos(i - 1), naturalAdvance);
      }
    });
    EXPECT_EQ(lineSizes, (std::vector<size_t>{3, 3, 2}));
  }
}

TEST(Justification, SparseRtlLineStaysAnchoredAtRight) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    BlockStyle style;
    style.alignment = CssTextAlign::Justify;
    style.isRtl = true;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    for (const char* word : {"אבג", "דהו", "זחטכ"}) text.addWord(word, EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(
        renderer, 0, 80,
        [&](std::unique_ptr<TextBlock> line, auto) {
          ASSERT_EQ(line->wordCount(), 2);
          EXPECT_EQ(line->wordXpos(0), 0);
          EXPECT_EQ(line->wordXpos(1), 56);
        },
        true, 0, 100, 1);
  }
}

TEST(InlineFontBoundaries, UsesTheRunFontForSpacesAndWrapping) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    renderer.fontSpaceWidths[42] = 9;
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    ParsedText text(hyphenation, false, style, 0);
    const auto slot = text.sizeSlotFor(1.5f);
    text.setSizeSlotFontId(slot, 42);
    text.addWord("a", EpdFontFamily::REGULAR, false, false, 0, 0, slot);
    text.addWord("b", EpdFontFamily::REGULAR, false, false, 0, 0, slot);
    text.addWord("ccc", EpdFontFamily::REGULAR);
    size_t count = 0;
    text.layoutAndExtractLines(renderer, 0, 26, [&](std::unique_ptr<TextBlock> line, auto) {
      if (count++ != 0) return;
      ASSERT_EQ(line->wordCount(), 2);
      EXPECT_EQ(line->wordXpos(0), 0);
      EXPECT_EQ(line->wordXpos(1), 17);
    });
    EXPECT_EQ(count, 2u);
  }
}

TEST(InlineFontBoundaries, DoesNotKernAcrossDifferentFaces) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    renderer.fontKerningAdjustments[42] = 5;
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    ParsedText text(hyphenation, false, style, 0);
    const auto slot = text.sizeSlotFor(1.5f);
    text.setSizeSlotFontId(slot, 42);
    text.addWord("a", EpdFontFamily::REGULAR, false, false, 0, 0, slot);
    text.addWord("b", EpdFontFamily::REGULAR, false, true);
    text.layoutAndExtractLines(
        renderer, 0, 100,
        [&](std::unique_ptr<TextBlock> line, auto) {
          ASSERT_EQ(line->wordCount(), 2);
          EXPECT_EQ(line->wordXpos(1), 10);  // 8 px advance plus 2 px tracking
        },
        true, 2);
  }
}

TEST(InlineFontBoundaries, VisualRtlOrderUsesEachRunFont) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    renderer.fontSpaceWidths[42] = 9;
    BlockStyle style;
    style.alignment = CssTextAlign::Right;
    style.isRtl = true;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    const auto slot = text.sizeSlotFor(1.5f);
    text.setSizeSlotFontId(slot, 42);
    text.addWord("א", EpdFontFamily::REGULAR, false, false, 0, 0, slot);
    text.addWord("ב", EpdFontFamily::REGULAR, false, false, 0, 0, slot);
    text.layoutAndExtractLines(renderer, 0, 100, [&](std::unique_ptr<TextBlock> line, auto) {
      ASSERT_EQ(line->wordCount(), 2);
      EXPECT_EQ(line->wordXpos(0), 75);
      EXPECT_EQ(line->wordXpos(1), 92);
    });
  }
}

TEST(InlineFontBoundaries, ReversedRtlSpaceMatchesLogicalWrapMetrics) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    renderer.fontSpaceWidths[42] = 9;
    BlockStyle style;
    style.alignment = CssTextAlign::Right;
    style.isRtl = true;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    const auto slot = text.sizeSlotFor(1.5f);
    text.setSizeSlotFontId(slot, 42);
    text.addWord("א", EpdFontFamily::REGULAR, false, false, 0, 0, slot);
    text.addWord("ב", EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(renderer, 0, 100, [&](std::unique_ptr<TextBlock> line, auto) {
      ASSERT_EQ(line->wordCount(), 2);
      EXPECT_EQ(line->wordXpos(0), 75);
      EXPECT_EQ(line->wordXpos(1), 92);
    });
  }
}

TEST(InlineFontBoundaries, MixedDirectionKeepsWrappingAndVisualWidthsConsistent) {
  for (const bool hyphenation : {false, true}) {
    GfxRenderer renderer;
    renderer.fontSpaceWidths[42] = 20;
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.isRtl = false;
    style.directionDefined = true;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    const auto slot = text.sizeSlotFor(1.5f);
    text.setSizeSlotFontId(slot, 42);
    text.addWord("x", EpdFontFamily::REGULAR);
    text.addWord("א", EpdFontFamily::REGULAR, false, false, 0, 0, slot);
    text.addWord("ב", EpdFontFamily::REGULAR);
    text.addWord("y", EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(renderer, 0, 60, [&](std::unique_ptr<TextBlock> line, auto) {
      ASSERT_EQ(line->wordCount(), 4);
      EXPECT_EQ(line->wordXpos(3), 52);
    });
  }
}

TEST(InlineFontBoundaries, MixedScriptsKeepTheLogicalLineWidth) {
  for (const bool rtl : {false, true}) {
    for (unsigned scripts = 0; scripts < 16; ++scripts) {
      for (unsigned sizes = 0; sizes < 16; ++sizes) {
        SCOPED_TRACE(::testing::Message() << "rtl=" << rtl << " scripts=" << scripts << " sizes=" << sizes);
        GfxRenderer renderer;
        renderer.fontSpaceWidths[42] = 9;
        BlockStyle style;
        style.alignment = CssTextAlign::Left;
        style.textAlignDefined = true;
        style.isRtl = rtl;
        style.directionDefined = true;
        style.textIndentDefined = true;
        ParsedText text(false, false, style, 0);
        const auto slot = text.sizeSlotFor(1.5f);
        text.setSizeSlotFontId(slot, 42);
        int expectedWidth = 32;
        for (unsigned i = 0; i < 4; ++i) {
          text.addWord((scripts & (1u << i)) ? "א" : "a", EpdFontFamily::REGULAR, false, false, 0, 0,
                       (sizes & (1u << i)) ? slot : 0);
          if (i < 3) expectedWidth += (sizes & (1u << i)) ? 9 : 4;
        }
        text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
          ASSERT_EQ(line->wordCount(), 4);
          int minX = line->wordXpos(0), maxX = minX;
          for (unsigned i = 1; i < 4; ++i) {
            minX = std::min(minX, static_cast<int>(line->wordXpos(i)));
            maxX = std::max(maxX, static_cast<int>(line->wordXpos(i)));
          }
          EXPECT_EQ(maxX - minX + 8, expectedWidth);
        });
      }
    }
  }
}

TEST(InlineFontBoundaries, MixedWordsAndPunctuationKeepTheLogicalLineWidth) {
  constexpr const char* tokens[] = {"aא", "אa", ".", "12"};
  for (const bool rtl : {false, true}) {
    for (unsigned combination = 0; combination < 256; ++combination) {
      for (unsigned sizes = 0; sizes < 16; ++sizes) {
        SCOPED_TRACE(::testing::Message() << "rtl=" << rtl << " words=" << combination << " sizes=" << sizes);
        GfxRenderer renderer;
        renderer.fontSpaceWidths[42] = 9;
        BlockStyle style;
        style.alignment = CssTextAlign::Left;
        style.textAlignDefined = true;
        style.isRtl = rtl;
        style.directionDefined = true;
        style.textIndentDefined = true;
        ParsedText text(false, false, style, 0);
        const auto slot = text.sizeSlotFor(1.5f);
        text.setSizeSlotFontId(slot, 42);
        int expectedWidth = 0;
        for (unsigned i = 0; i < 4; ++i) {
          const char* token = tokens[(combination >> (i * 2)) & 3];
          expectedWidth += renderer.getTextAdvanceX(0, token, EpdFontFamily::REGULAR);
          text.addWord(token, EpdFontFamily::REGULAR, false, false, 0, 0, (sizes & (1u << i)) ? slot : 0);
          if (i < 3) expectedWidth += (sizes & (1u << i)) ? 9 : 4;
        }
        text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
          ASSERT_EQ(line->wordCount(), 4);
          int minX = 200, maxRight = 0;
          for (unsigned i = 0; i < 4; ++i) {
            minX = std::min(minX, static_cast<int>(line->wordXpos(i)));
            maxRight = std::max(maxRight, static_cast<int>(line->wordXpos(i)) +
                                              renderer.getTextAdvanceX(0, line->wordText(i), EpdFontFamily::REGULAR));
          }
          EXPECT_EQ(maxRight - minX, expectedWidth);
        });
      }
    }
  }
}

TEST(InlineFontBoundaries, MixedScriptsPreserveAttachedAndZeroWidthBoundaries) {
  const char* tokens[] = {"a", "א", "漢", "b"};
  for (const bool rtl : {false, true}) {
    for (const bool attached : {false, true}) {
      for (unsigned boundaries = 0; boundaries < 8; ++boundaries) {
        for (unsigned sizes = 0; sizes < 16; ++sizes) {
          SCOPED_TRACE(::testing::Message() << rtl << "," << attached << "," << boundaries << "," << sizes);
          GfxRenderer renderer;
          renderer.fontSpaceWidths[42] = 9;
          BlockStyle style;
          style.alignment = CssTextAlign::Left;
          style.textAlignDefined = true;
          style.isRtl = rtl;
          style.directionDefined = true;
          style.textIndentDefined = true;
          ParsedText text(false, false, style, 0);
          const auto slot = text.sizeSlotFor(1.5f);
          text.setSizeSlotFontId(slot, 42);
          int expectedWidth = 32;
          for (unsigned i = 0; i < 4; ++i) {
            const bool special = i > 0 && (boundaries & (1u << (i - 1)));
            text.addWord(tokens[i], EpdFontFamily::REGULAR, false, special && attached, 0, 0,
                         (sizes & (1u << i)) ? slot : 0, special && !attached);
            if (i > 0 && !special) expectedWidth += (sizes & (1u << (i - 1))) ? 9 : 4;
          }
          text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
            ASSERT_EQ(line->wordCount(), 4);
            int minX = 200, maxRight = 0;
            for (unsigned i = 0; i < 4; ++i) {
              minX = std::min(minX, static_cast<int>(line->wordXpos(i)));
              maxRight = std::max(maxRight, static_cast<int>(line->wordXpos(i)) + 8);
            }
            EXPECT_EQ(maxRight - minX, expectedWidth);
          });
        }
      }
    }
  }
}

TEST(InlineFontBoundaries, MixedDirectionKeepsNoBreakSpaceWidth) {
  for (const bool rtl : {false, true}) {
    GfxRenderer renderer;
    renderer.fontSpaceWidths[42] = 9;
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textAlignDefined = true;
    style.isRtl = rtl;
    style.directionDefined = true;
    style.textIndentDefined = true;
    ParsedText text(false, false, style, 0);
    const auto slot = text.sizeSlotFor(1.5f);
    text.setSizeSlotFontId(slot, 42);
    text.addWord("a", EpdFontFamily::REGULAR);
    text.addWord(" ", EpdFontFamily::REGULAR, false, true);
    text.addWord("א", EpdFontFamily::REGULAR, false, true, 0, 0, slot);
    text.addWord("b", EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
      ASSERT_EQ(line->wordCount(), 4);
      int minX = 200, maxRight = 0;
      for (uint16_t i = 0; i < line->wordCount(); ++i) {
        minX = std::min(minX, static_cast<int>(line->wordXpos(i)));
        const int width = std::string_view(line->wordText(i)) == " " ? 4 : 8;
        maxRight = std::max(maxRight, static_cast<int>(line->wordXpos(i)) + width);
      }
      EXPECT_EQ(maxRight - minX, 37);
    });
  }
}

TEST(PartialLineLayout, BoundedLinesReserveRubyOverhangAtBothMargins) {
  for (const bool hyphenation : {false, true}) {
    for (const bool rubyFirst : {false, true}) {
      GfxRenderer renderer;
      ParsedText text(hyphenation, false, BlockStyle{}, 0);
      text.addWord(rubyFirst ? "a" : "word", EpdFontFamily::REGULAR);
      text.addWord(rubyFirst ? "word" : "a", EpdFontFamily::REGULAR);
      text.addWord("tail", EpdFontFamily::REGULAR);
      text.setRubyForWordAt(rubyFirst ? 0 : 1, "ruby");
      text.layoutAndExtractLines(
          renderer, 0, 52, [&](std::unique_ptr<TextBlock> line, auto) { EXPECT_EQ(line->wordCount(), 1); }, true, 0,
          100, 1);
    }
  }
}

TEST(PartialLineLayout, FollowingTextCanAbsorbRubyOverhang) {
  for (const bool hyphenation : {false, true}) {
    for (const bool attached : {false, true}) {
      for (const size_t limit : {size_t{1}, SIZE_MAX}) {
        GfxRenderer renderer;
        ParsedText text(hyphenation, false, BlockStyle{}, 0);
        text.addWord("a", EpdFontFamily::REGULAR);
        text.setRubyForWordAt(0, attached ? "ruby" : "longer");
        text.addWord("b", EpdFontFamily::REGULAR, false, attached);
        text.layoutAndExtractLines(
            renderer, 0, attached ? 38 : 58,
            [&](std::unique_ptr<TextBlock> line, auto) { EXPECT_EQ(line->wordCount(), 2); }, true, 0, 100, limit);
        EXPECT_TRUE(text.isEmpty());
      }
    }
  }
}
