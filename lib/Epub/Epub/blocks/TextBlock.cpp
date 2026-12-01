#include "TextBlock.h"

#include <BidiUtils.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <MemoryManager.h>
#include <Serialization.h>
#include <ShapingTokens.h>
#include <Utf8.h>
#include <TextBuffer.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

#include "../../../../src/fontIds.h"
#include "../CjkBreaks.h"

namespace {
// These are the existing serialized fields in their existing order, without
// the padding and layout-only members present in BlockStyle itself.
template <typename Style, typename Visitor>
void visitCachedStyle(Style& style, Visitor&& visit) {
  visit(style.alignment);
  visit(style.textAlignDefined);
  visit(style.marginTop);
  visit(style.marginBottom);
  visit(style.marginLeft);
  visit(style.marginRight);
  visit(style.paddingTop);
  visit(style.paddingBottom);
  visit(style.paddingLeft);
  visit(style.paddingRight);
  visit(style.textIndent);
  visit(style.textIndentDefined);
  visit(style.isRtl);
  visit(style.directionDefined);
  visit(style.characterSpacing);
  visit(style.fontId);
}

constexpr size_t CACHED_STYLE_BYTES = sizeof(CssTextAlign) + 4 * sizeof(bool) + 9 * sizeof(int16_t) + sizeof(int8_t) +
                                      sizeof(int32_t) + sizeof(uint8_t);  // includes the following font flag
static_assert(CACHED_STYLE_BYTES <= 64, "cached line style should fit on the stack");
constexpr size_t HEADER_FLAGS_OFFSET = sizeof(uint16_t);
constexpr uint8_t LINE_HAS_FOCUS = 1;
constexpr uint8_t LINE_HAS_RUBY = 2;
constexpr uint8_t LINE_HAS_DISPLAY = 4;
constexpr size_t HEADER_TEXT_OFFSET = HEADER_FLAGS_OFFSET + sizeof(uint8_t);
constexpr size_t HEADER_PARAGRAPH_OFFSET = HEADER_TEXT_OFFSET + sizeof(uint16_t);
constexpr size_t CACHED_HEADER_BYTES = HEADER_PARAGRAPH_OFFSET + sizeof(uint16_t);
}  // namespace

size_t TextBlock::arenaSize(const uint16_t wordCount, const bool hasFocus, const uint16_t textBytes,
                            const bool hasDisplay, const uint16_t displayBytes) {
  // Layout documented in TextBlock.h: 16-bit arrays first, then 8-bit arrays, then text.
  size_t size =
      static_cast<size_t>(wordCount) * (sizeof(SourceRange) + sizeof(uint16_t) + sizeof(int16_t) + sizeof(uint8_t));
  if (hasFocus) {
    size += static_cast<size_t>(wordCount) * (sizeof(uint16_t) + sizeof(uint8_t));
  }
  return size + textBytes + (hasDisplay ? wordCount * sizeof(uint16_t) + displayBytes : 0);
}

void TextBlock::bindArenaPointers() {
  uint8_t* base = arena.get();
  const size_t wc = numWords;
  sourceRanges = reinterpret_cast<const SourceRange*>(base);
  base += wc * sizeof(SourceRange);
  textOffArr = reinterpret_cast<const uint16_t*>(base);
  xposArr = reinterpret_cast<const int16_t*>(base + wc * 2);
  size_t off = wc * 4;
  if (focusPresent) {
    focusSplitXArr = reinterpret_cast<const uint16_t*>(base + off);
    off += wc * 2;
  }
  if (displayPresent) {
    off += wc * 2;
  }
  stylesArr = base + off;
  off += wc;
  if (focusPresent) {
    focusBoundaryArr = base + off;
    off += wc;
  }
  textArr = reinterpret_cast<const char*>(base + off);
}

TextBlock::TextBlock(const std::vector<std::string>& words, const std::vector<int16_t>& wordXpos,
                     const std::vector<EpdFontFamily::Style>& wordStyles, const std::vector<uint8_t>& focusBoundary,
                     const std::vector<uint16_t>& focusSplitX, const BlockStyle& blockStyle,
                     std::vector<std::string> rubyTexts, std::vector<LinkSpan> linkSpans,
                     const std::vector<SourceRange>& ranges, const uint16_t paragraphStartWord,
                     const DisplayForms displayWords)
    : blockStyle(blockStyle),
      paragraphStartWord(paragraphStartWord),
      rubyTexts(std::move(rubyTexts)),
      linkSpans(std::move(linkSpans)) {
  // Same invariant as deserialize(): a block never holds an all-empty rubyTexts, so a
  // ruby-less line costs nothing beyond its arena. Normalize other callers' all-empty
  // vectors as well; move-assigning an empty vector frees the buffer (clear() would not).
  if (std::none_of(this->rubyTexts.begin(), this->rubyTexts.end(),
                   [](const std::string& text) { return !text.empty(); })) {
    this->rubyTexts = std::vector<std::string>{};
  }

  // Focus annotations are optional: empty vectors mean no word in this block has a split.
  // When present, they must be sized in lockstep with words[].
  const bool hasFocus = !focusBoundary.empty();
  const bool hasDisplay = displayWords.data != nullptr;
  if ((!ranges.empty() && ranges.size() != words.size()) || words.size() != wordXpos.size() ||
      words.size() != wordStyles.size() || words.size() > 10000 ||
      (paragraphStartWord != UINT16_MAX && paragraphStartWord >= words.size()) ||
      (hasFocus && (words.size() != focusBoundary.size() || words.size() != focusSplitX.size())) ||
      (hasDisplay && displayWords.size != words.size()) || (!hasDisplay && displayWords.size != 0)) {
    LOG_ERR("TXB", "Construction failed: size mismatch (words=%u, xpos=%u, styles=%u, boundary=%u, splitX=%u)",
            static_cast<uint32_t>(words.size()), static_cast<uint32_t>(wordXpos.size()),
            static_cast<uint32_t>(wordStyles.size()), static_cast<uint32_t>(focusBoundary.size()),
            static_cast<uint32_t>(focusSplitX.size()));
    isValid = false;
    return;
  }

  numWords = static_cast<uint16_t>(words.size());
  focusPresent = hasFocus;
  if (numWords == 0) {
    return;  // valid empty block, no arena
  }

  // Pass 1: total text size, one NUL per word. A line is at most a physical
  // row of the page, so uint16_t offsets are ample; reject anything larger.
  size_t totalText = 0;
  for (const auto& w : words) totalText += w.size() + 1;
  if (totalText > UINT16_MAX) {
    LOG_ERR("TXB", "Construction failed: text size %u exceeds arena limit", static_cast<uint32_t>(totalText));
    numWords = 0;
    focusPresent = false;
    isValid = false;
    return;
  }
  textBytes = static_cast<uint16_t>(totalText);

  size_t totalDisplay = 0;
  if (hasDisplay) {
    for (size_t i = 0; i < words.size(); ++i) {
      const size_t bytes = displayWords.data[i].size();
      if (!bytes) continue;
      if (bytes >= UINT16_MAX || totalDisplay > UINT16_MAX - 1 - bytes) {
        LOG_ERR("TXB", "Display text exceeds arena limit");
        isValid = false;
        return;
      }
      totalDisplay += bytes + 1;
    }
  }
  displayPresent = totalDisplay != 0;
  displayBytes = static_cast<uint16_t>(totalDisplay);
  const size_t size = arenaSize(numWords, focusPresent, textBytes, displayPresent, displayBytes);
  arena = makeUniqueNoThrow<uint8_t[]>(size);
  if (!arena) {
    // Evict rebuildable caches (SD-font mini data, render glyph cache) and
    // retry once before declaring the line lost.
    freeink::MemoryManager::instance().ensureFree(size + 4 * 1024);
    arena = makeUniqueNoThrow<uint8_t[]>(size);
  }
  if (!arena) {
    LOG_ERR("TXB", "OOM: arena %u bytes", static_cast<uint32_t>(size));
    numWords = 0;
    textBytes = 0;
    focusPresent = false;
    isValid = false;
    return;
  }
  bindArenaPointers();

  // Pass 2: fill. Mutable aliases of the const views bound above.
  auto* textOff = const_cast<uint16_t*>(textOffArr);
  auto* xpos = const_cast<int16_t*>(xposArr);
  auto* styles = const_cast<uint8_t*>(stylesArr);
  auto* text = const_cast<char*>(textArr);
  uint16_t off = 0;
  for (uint16_t i = 0; i < numWords; i++) {
    const_cast<SourceRange*>(sourceRanges)[i] = ranges.empty() ? SourceRange{} : ranges[i];
    textOff[i] = off;
    xpos[i] = wordXpos[i];
    styles[i] = static_cast<uint8_t>(wordStyles[i]);
    memcpy(text + off, words[i].data(), words[i].size());
    off += static_cast<uint16_t>(words[i].size());
    text[off++] = '\0';
  }
  if (focusPresent) {
    auto* splitX = const_cast<uint16_t*>(focusSplitXArr);
    auto* boundary = const_cast<uint8_t*>(focusBoundaryArr);
    for (uint16_t i = 0; i < numWords; i++) {
      splitX[i] = focusSplitX[i];
      boundary[i] = focusBoundary[i];
    }
  }
  if (displayPresent) {
    auto* offsets = const_cast<uint16_t*>(displayOffsets());
    auto* display = const_cast<char*>(displayText());
    uint16_t displayOffset = 0;
    for (uint16_t i = 0; i < numWords; ++i) {
      const TextBuffer& form = displayWords.data[i];
      if (form.empty()) {
        offsets[i] = UINT16_MAX;
        continue;
      }
      offsets[i] = displayOffset;
      memcpy(display + displayOffset, form.data(), form.size());
      displayOffset += static_cast<uint16_t>(form.size());
      display[displayOffset++] = '\0';
    }
  }
}

bool TextBlock::hasRuby() const { return !rubyTexts.empty(); }

bool TextBlock::setWordFonts(const uint8_t* slots, const int32_t (&fonts)[MAX_WORD_FONTS]) {
  wordFontData = makeUniqueNoThrow<uint8_t[]>(sizeof(fonts) + numWords);
  if (!wordFontData) return false;
  memcpy(wordFontData.get(), fonts, sizeof(fonts));
  memcpy(wordFontData.get() + sizeof(fonts), slots, numWords);
  return true;
}

int TextBlock::renderFontId(const GfxRenderer& renderer, const int fontId, const int sectionFontId) {
  return fontId == sectionFontId || renderer.ensureFontLoaded(fontId) ? fontId : sectionFontId;
}

bool TextBlock::visitDisplayFaces(const int sectionFontId, const ShapedFaceVisitor visitor, void* context) const {
  if (!isValid || !visitor) return false;
  if (!displayPresent) return true;
  for (uint16_t i = 0; i < numWords; ++i) {
    if (displayForm(i) &&
        !visitor(context, wordFontId(i, sectionFontId), static_cast<uint8_t>(wordStyle(i)) & 3))
      return false;
  }
  return true;
}

bool TextBlock::visitShapedFaces(const int sectionFontId, const ShapedFaceVisitor visitor, void* context) const {
  if (!isValid || !visitor) return false;
  if (!displayPresent) return true;
  for (uint16_t i = 0; i < numWords; ++i) {
    const char* display = displayForm(i);
    if (!display) continue;
    auto* cursor = reinterpret_cast<const uint8_t*>(display);
    shaping::PendingGlyph pending;
    while (*cursor) {
      const uint32_t cp = utf8NextCodepoint(&cursor);
      if (!cp) break;
      if (pending.consume(cp)) continue;
      if (pending.isGlyph(cp)) {
        if (!visitor(context, wordFontId(i, sectionFontId), static_cast<uint8_t>(wordStyle(i)) & 3)) return false;
        break;
      }
      pending.reset();
    }
  }
  return true;
}

int TextBlock::wordFontId(const uint16_t i, const int sectionFontId) const {
  if (!wordFontData) return blockFontId(sectionFontId);
  const uint8_t slot = wordFontData[sizeof(int32_t) * MAX_WORD_FONTS + i] & ~SMALL_CAPS_SLOT_FLAG;
  if (slot == 0) return blockFontId(sectionFontId);
  int32_t font = 0;
  memcpy(&font, wordFontData.get() + sizeof(int32_t) * (slot - 1), sizeof(font));
  return font;
}

int TextBlock::renderWordFontId(const GfxRenderer& renderer, uint16_t i, int sectionFontId) const {
  const int font = wordFontId(i, sectionFontId);
  if (!displayForm(i)) return renderFontId(renderer, font, sectionFontId);
  if (renderer.ensureFontLoaded(font)) return font;
  LOG_ERR("TXB", "Stored display face %d is unavailable", font);
  return 0;
}

int TextBlock::lineAscent(const GfxRenderer& renderer, const int sectionFontId) const {
  int ascent = renderer.getFontAscenderSize(renderFontId(renderer, blockFontId(sectionFontId), sectionFontId));
  if (!wordFontData) return ascent;
  for (uint8_t slot = 0; slot < MAX_WORD_FONTS; ++slot) {
    int32_t font = 0;
    memcpy(&font, wordFontData.get() + sizeof(int32_t) * slot, sizeof(font));
    if (font != 0) ascent = std::max(ascent, renderer.getFontAscenderSize(renderFontId(renderer, font, sectionFontId)));
  }
  return ascent;
}

int TextBlock::wordYOffset(const GfxRenderer& renderer, const int sectionFontId, const uint16_t i) const {
  if (!wordFontData) return 0;
  return lineAscent(renderer, sectionFontId) -
         renderer.getFontAscenderSize(renderWordFontId(renderer, i, sectionFontId));
}

int TextBlock::extraAscent(const GfxRenderer& renderer, const int sectionFontId) const {
  if (!wordFontData) return 0;
  return lineAscent(renderer, sectionFontId) -
         renderer.getFontAscenderSize(renderFontId(renderer, blockFontId(sectionFontId), sectionFontId));
}

void TextBlock::render(const GfxRenderer& renderer, const int sectionFontId, const int x, const int y) const {
  if (!isValid) {
    LOG_ERR("TXB", "Render skipped: invalid block");
    return;
  }
  // A sized variant that can no longer be loaded falls back to the section font.
  const int fontId = renderFontId(renderer, blockFontId(sectionFontId), sectionFontId);
  const int8_t tracking = blockStyle.characterSpacing;

  const bool scanning = renderer.isFontCacheScanning();
  if (scanning && fontId == blockFontId(sectionFontId) && !focusPresent && !wordFontData && !displayPresent &&
      !hasRuby()) {
    // Prewarming records text only; positions and baseline metrics are unused.
    for (uint16_t i = 0; i < numWords; ++i) {
      const char* word = wordText(i);
      const auto baseDir =
          static_cast<BidiUtils::BidiBaseDir>(BidiUtils::detectParagraphLevel(word, blockStyle.isRtl ? 1 : 0));
      renderer.drawText(fontId, 0, 0, word, true, wordStyle(i), baseDir, tracking);
    }
    return;
  }
  // Words in other sizes share the baseline set by the line's tallest font.
  const int ascender = lineAscent(renderer, sectionFontId);

  // Resolve ruby positions. Layout (extractLine) has already reserved extraStartOffset on the
  // left and extraEndOffset on the right, so the centered rubyX is always within the page margins.
  struct RubyDrawInfo {
    int x = 0;  // spread == 0: centered x. spread > 0: left edge of the base text.
    std::string_view text;
    BidiUtils::BidiBaseDir baseDir{};
    // ruby-align: space-around. >0 when the ruby is narrower than its base: the width difference
    // to distribute over the ruby tokens. 0 means plain centering.
    int spread = 0;
    // Gap before the first and after the last ruby token. Uncapped it is spread / 2n, but it is
    // limited to half a base character; the inner gaps absorb the remainder.
    int edge = 0;
    std::vector<size_t> breaks;  // token boundaries inside `text` (see CjkBreaks)
  };
  // Copies ruby token k of s (tokens are delimited by br) into out.
  const auto rubyToken = [](std::string_view s, const std::vector<size_t>& br, const size_t k, std::string& out) {
    const size_t b = k == 0 ? 0 : br[k - 1];
    const size_t e = k == br.size() ? s.size() : br[k];
    out.assign(s.data() + b, e - b);
  };
  const bool blockHasRuby = hasRuby();
  std::vector<RubyDrawInfo> rubies;
  if (blockHasRuby && !scanning) {
    // Sparse ruby lines need draw state only for non-empty annotations.
    const auto end = rubyTexts.begin() + std::min<size_t>(numWords, rubyTexts.size());
    const size_t rubyCount =
        std::count_if(rubyTexts.begin(), end, [](const std::string& text) { return !text.empty(); });
    rubies.resize(rubyCount);
    size_t rubyIndex = 0;
    for (uint16_t i = 0; i < numWords; i++) {
      if (i < rubyTexts.size() && !rubyTexts[i].empty() && (wordStyle(i) & EpdFontFamily::RUBY_CONTINUE) == 0) {
        int groupWordCount = 1;
        while (i + groupWordCount < numWords && (wordStyle(i + groupWordCount) & EpdFontFamily::RUBY_CONTINUE) != 0) {
          groupWordCount++;
        }
        // Whole-string width: the same measure layout uses to decide whether the ruby overhangs.
        const int rubyWidth = renderer.getTextAdvanceX(fontId, rubyTexts[i].c_str(), EpdFontFamily::SUP, tracking);
        const int leaderWordX = xposArr[i] + x;
        const auto baseDir =
            static_cast<BidiUtils::BidiBaseDir>(BidiUtils::detectParagraphLevel(wordText(i), blockStyle.isRtl ? 1 : 0));

        const int lastWordIdx = i + groupWordCount - 1;
        const int lastWordWidth =
            renderer.getTextAdvanceX(fontId, wordText(lastWordIdx), wordStyle(lastWordIdx), tracking);
        const int groupActualWidth = (xposArr[lastWordIdx] + lastWordWidth) - xposArr[i];

        RubyDrawInfo& info = rubies[rubyIndex++];
        info.text = rubyTexts[i];
        info.baseDir = baseDir;
        info.x = leaderWordX - (rubyWidth - groupActualWidth) / 2;  // default: centered

        // CSS Ruby ruby-align: space-around. When the ruby is narrower than its base, the free space is
        // split so that each gap between ruby characters is twice the gap at either end; the centers
        // still coincide. A ruby with a single token (e.g. Latin text) degenerates to centering.
        if (rubyWidth < groupActualWidth) {
          auto breaks = CjkBreaks::characterBreakByteOffsets(rubyTexts[i]);
          if (!breaks.empty()) {
            int tokenSum = 0;
            std::string tok;
            for (size_t k = 0; k <= breaks.size(); ++k) {
              rubyToken(info.text, breaks, k, tok);
              tokenSum += renderer.getTextAdvanceX(fontId, tok.c_str(), EpdFontFamily::SUP, tracking);
            }
            if (tokenSum < groupActualWidth) {
              // Count base characters (UTF-8 lead bytes) to get the average base character width.
              int baseChars = 0;
              for (int k = 0; k < groupWordCount; ++k) {
                for (const char* p = wordText(i + k); *p; ++p) {
                  if ((static_cast<uint8_t>(*p) & 0xC0) != 0x80) baseChars++;
                }
              }
              baseChars = std::max(baseChars, 1);
              // CSS Ruby: the start/end spacing is capped at half the size of one base character.
              const int edgeCap = groupActualWidth / (2 * baseChars);

              const int n = static_cast<int>(breaks.size()) + 1;
              info.x = leaderWordX;
              info.spread = groupActualWidth - tokenSum;
              info.edge = std::min(info.spread / (2 * n), edgeCap);
              info.breaks = std::move(breaks);
            }
          }
        }
        i += groupWordCount - 1;
      }
    }
  }

  struct DecorationLineTracker {
    EpdFontFamily::Style style;
    int startX = -1;
    int endX = -1;
    int yPos = 0;

    bool active() const { return startX != -1; }
    void reset() {
      startX = -1;
      endX = -1;
      yPos = 0;
    }
  };

  DecorationLineTracker decorationLines[] = {
      {EpdFontFamily::UNDERLINE},
      {EpdFontFamily::STRIKETHROUGH},
  };

  const auto flushDecoration = [&](DecorationLineTracker& line) {
    if (line.active()) {
      renderer.drawLine(line.startX, line.yPos, line.endX, line.yPos, 2, true);
      line.reset();
    }
  };
  const auto flushDecorations = [&]() {
    for (auto& line : decorationLines) {
      flushDecoration(line);
    }
  };

  // Loop-invariant: hoisted out of the word loop so rubyTexts is scanned once,
  // not once per word.
  const int rubyShift = blockHasRuby ? ascender / 2 : 0;
  size_t rubyIndex = 0;

  for (uint16_t i = 0; i < numWords; i++) {
    const char* word = wordText(i);
    const GfxRenderer::LaidOutText laidOut{word, displayForm(i)};
    const int wordX = xposArr[i] + x;
    const EpdFontFamily::Style currentStyle = wordStyle(i);
    const auto baseDir =
        static_cast<BidiUtils::BidiBaseDir>(BidiUtils::detectParagraphLevel(word, blockStyle.isRtl ? 1 : 0));
    const uint8_t boundary = focusBoundary(i);
    const int wordFont =
        displayForm(i) ? renderWordFontId(renderer, i, sectionFontId)
                       : (wordFontData ? renderFontId(renderer, wordFontId(i, sectionFontId), sectionFontId) : fontId);
    if (displayForm(i) && !renderer.ensureFontLoaded(wordFont)) continue;
    const int wordAscender = wordFont == fontId && !wordFontData ? ascender : renderer.getFontAscenderSize(wordFont);

    // SUP/SUB shift the baseline passed to drawText; the glyph is also scaled 50% inside
    // drawText, so these offsets are chosen relative to the full-size ascender:
    //   SUP: raise by 40% of ascender — sits clearly above the cap-height
    //   SUB: lower by 25% of ascender — descends below baseline without clashing with ascenders below
    int wordY = y + rubyShift + (ascender - wordAscender);
    if ((currentStyle & EpdFontFamily::SUP) != 0) {
      wordY -= ascender * 2 / 5;
    } else if ((currentStyle & EpdFontFamily::SUB) != 0) {
      wordY += ascender / 4;
    }

    const int drawX = wordX;

    if (boundary > 0) {
      // Place the logical prefix on the right for RTL words. Each run is reordered by drawText.
      // The bold prefix is bounded to 9 codepoints by the clamp on targetBoldChars in
      // ParsedText::addWord; 9 UTF-8 codepoints occupy at most 9 * 4 = 36 bytes, +1 for null = 37.
      // The split offset is computed at cache-creation time to avoid font metric lookups at render time.
      static constexpr size_t MAX_FOCUS_PREFIX_BYTES = 9 * 4 + 1;
      char boldBuf[40];
      static_assert(sizeof(boldBuf) >= MAX_FOCUS_PREFIX_BYTES,
                    "boldBuf too small for max focus prefix (9 codepoints * 4 UTF-8 bytes + null)");
      const auto boldStyle = static_cast<EpdFontFamily::Style>(currentStyle | EpdFontFamily::BOLD);
      const size_t boldLen =
          std::min<size_t>({static_cast<size_t>(boundary), static_cast<size_t>(wordTextLen(i)), sizeof(boldBuf) - 1});
      memcpy(boldBuf, word, boldLen);
      boldBuf[boldLen] = '\0';
      // Numeric runs keep LTR order even inside an RTL paragraph. Match layout.
      const bool rtl = BidiUtils::startsWithRtl(word);
      const int prefixX = drawX + (rtl ? focusSplitXArr[i] : 0);
      const int suffixX = drawX + (rtl ? 0 : focusSplitXArr[i]);
      renderer.drawText(wordFont, prefixX, wordY, boldBuf, true, boldStyle, baseDir, tracking);
      renderer.drawText(wordFont, suffixX, wordY, word + boldLen, true, currentStyle, baseDir, tracking);
    } else {
      renderer.drawText(wordFont, drawX, wordY, laidOut, true, currentStyle, baseDir, tracking);
    }

    // Horizontal ruby text rendering
    if (blockHasRuby && i < rubyTexts.size() && !rubyTexts[i].empty() &&
        (wordStyle(i) & EpdFontFamily::RUBY_CONTINUE) == 0) {
      if (scanning) {
        renderer.drawText(fontId, 0, 0, rubyTexts[i].c_str(), true, EpdFontFamily::SUP);
      } else {
        const int rubyY = wordY - ascender;
        const RubyDrawInfo& ruby = rubies[rubyIndex++];
        if (ruby.spread == 0) {
          renderer.drawText(fontId, ruby.x, rubyY, rubyTexts[i].c_str(), true, EpdFontFamily::SUP, ruby.baseDir,
                            tracking);
        } else {
          // The edge gap is capped (see layout), so the remaining space is split evenly over the n-1
          // gaps between tokens. Token k starts after the edge gap plus k inner gaps. Computed from k
          // rather than by accumulating a rounded gap, so rounding error does not build up.
          const int n = static_cast<int>(ruby.breaks.size()) + 1;  // n >= 2 here
          const int innerTotal = ruby.spread - 2 * ruby.edge;
          int pen = 0;
          std::string tok;
          for (int k = 0; k < n; ++k) {
            const int tokenIndex = ruby.baseDir == BidiUtils::BidiBaseDir::RTL ? n - 1 - k : k;
            rubyToken(ruby.text, ruby.breaks, static_cast<size_t>(tokenIndex), tok);
            const int gx = ruby.x + pen + ruby.edge + (innerTotal * k + (n - 1) / 2) / (n - 1);
            renderer.drawText(fontId, gx, rubyY, tok.c_str(), true, EpdFontFamily::SUP, ruby.baseDir, tracking);
            pen += renderer.getTextAdvanceX(fontId, tok.c_str(), EpdFontFamily::SUP, tracking);
          }
        }
      }
    }

    if (scanning) {
      continue;
    }

    if (EpdFontFamily::hasTextDecoration(currentStyle)) {
      int lineStartX = drawX;
      int lineWidth = renderer.getTextAdvanceX(wordFont, laidOut, currentStyle, tracking, baseDir,
                                               GfxRenderer::TextMeasureMode::Rendered);

      // Do not decorate the synthetic em-space used for paragraph indentation.
      if (wordTextLen(i) >= 3 && static_cast<uint8_t>(word[0]) == 0xE2 && static_cast<uint8_t>(word[1]) == 0x80 &&
          static_cast<uint8_t>(word[2]) == 0x83) {
        const char* visibleDisplay =
            laidOut.display && std::strncmp(laidOut.display, "\xe2\x80\x83", 3) == 0 ? laidOut.display + 3 : nullptr;
        const GfxRenderer::LaidOutText visibleText{word + 3, visibleDisplay};
        lineStartX += renderer.getTextAdvanceX(wordFont, "\xe2\x80\x83", currentStyle, tracking, baseDir,
                                               GfxRenderer::TextMeasureMode::Rendered);
        lineWidth = renderer.getTextAdvanceX(wordFont, visibleText, currentStyle, tracking, baseDir,
                                             GfxRenderer::TextMeasureMode::Rendered);
      }

      for (auto& line : decorationLines) {
        if ((currentStyle & line.style) == 0) {
          flushDecoration(line);
          continue;
        }

        int offset = 2;
        if (line.style == EpdFontFamily::STRIKETHROUGH) {
          int32_t advance = 0;
          int height = 0;
          const bool smallCaps = (currentStyle & EpdFontFamily::SMALL_CAPS) != 0;
          if (!renderer.getCodepointMetrics(wordFont, smallCaps ? 'X' : 'x', currentStyle, advance, height) ||
              height <= 0) {
            height = wordAscender * 2 / 3;
          }
          if ((currentStyle & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0) {
            height = (height + 1) / 2;
          } else if (smallCaps) {
            height = (height * 3 + 3) / 4;
          }
          offset = -std::max(1, height / 2);
        }
        const int lineY = wordY + wordAscender + offset;
        if (line.active() && line.yPos != lineY) {
          flushDecoration(line);
        }
        if (!line.active()) {
          line.startX = lineStartX;
          line.yPos = lineY;
        }
        line.endX = lineStartX + lineWidth;
      }
    } else {
      flushDecorations();
    }
  }
  flushDecorations();
}

bool TextBlock::serialize(HalFile& file, bool allowDisplay) const {
  if (!isValid || (displayPresent && !allowDisplay)) {
    LOG_ERR("TXB", "Serialization failed: invalid block");
    return false;
  }

  // Word data: scalars, then the arena verbatim -- its in-memory layout is
  // exactly the on-disk layout (see TextBlock.h), so one write covers all
  // per-word arrays and the text blob.
  std::array<uint8_t, CACHED_HEADER_BYTES> header{};
  memcpy(header.data(), &numWords, sizeof(numWords));
  const bool hasAnnotations = hasRuby();
  header[HEADER_FLAGS_OFFSET] = (focusPresent ? LINE_HAS_FOCUS : 0) | (hasAnnotations ? LINE_HAS_RUBY : 0) |
                                (displayPresent ? LINE_HAS_DISPLAY : 0);
  memcpy(header.data() + HEADER_TEXT_OFFSET, &textBytes, sizeof(textBytes));
  memcpy(header.data() + HEADER_PARAGRAPH_OFFSET, &paragraphStartWord, sizeof(paragraphStartWord));
  if (file.write(header.data(), header.size()) != header.size()) {
    LOG_ERR("TXB", "Serialization failed: line header");
    return false;
  }
  if (displayPresent && !serialization::tryWritePod(file, displayBytes)) return false;
  if (numWords > 0) {
    const size_t size = arenaSize(numWords, focusPresent, textBytes, displayPresent, displayBytes);
    if (file.write(arena.get(), size) != size) {
      LOG_ERR("TXB", "Serialization failed: arena write (%u bytes)", static_cast<uint32_t>(size));
      return false;
    }
  }

  // Ruby-free lines have no per-word annotation records.
  if (hasAnnotations) {
    for (size_t i = 0; i < numWords; i++) {
      const uint32_t emptyLength = 0;
      if ((i < rubyTexts.size() && !serialization::tryWriteString(file, rubyTexts[i])) ||
          (i >= rubyTexts.size() && !serialization::tryWritePod(file, emptyLength))) {
        LOG_ERR("TXB", "Serialization failed: ruby text");
        return false;
      }
    }
  }

  // Keep the existing byte order while writing the style and font flag in one call.
  const uint8_t hasWordFonts = wordFontData ? 1 : 0;
  std::array<uint8_t, CACHED_STYLE_BYTES> serializedStyle{};
  size_t styleOffset = 0;
  bool validStyleSize = true;
  const auto append = [&](const auto& value) {
    if (sizeof(value) > serializedStyle.size() - styleOffset) {
      validStyleSize = false;
      return;
    }
    memcpy(serializedStyle.data() + styleOffset, &value, sizeof(value));
    styleOffset += sizeof(value);
  };
  visitCachedStyle(blockStyle, append);
  append(hasWordFonts);
  if (!validStyleSize || styleOffset != serializedStyle.size() ||
      file.write(serializedStyle.data(), serializedStyle.size()) != serializedStyle.size()) {
    LOG_ERR("TXB", "Serialization failed: line style");
    return false;
  }

  // Per-word fonts: the font table and one slot per word follow the flag.
  if (hasWordFonts) {
    const size_t size = sizeof(int32_t) * MAX_WORD_FONTS + numWords;
    if (file.write(wordFontData.get(), size) != size) {
      LOG_ERR("TXB", "Serialization failed: word fonts");
      return false;
    }
  }

  return true;
}

TextBlock::DecodeResult TextBlock::deserializeInto(HalFile& file, TextBlock& output, size_t& consumed, bool allowRuby,
                                                   bool allowDisplay) {
  consumed = 0;
  std::array<uint8_t, CACHED_HEADER_BYTES> header{};
  const int headerBytesRead = file.read(header.data(), header.size());
  if (headerBytesRead != static_cast<int>(header.size())) {
    LOG_ERR("TXB", "Deserialization failed: line header");
    return DecodeResult::Invalid;
  }
  consumed += header.size();
  uint16_t wc = 0;
  const uint8_t flags = header[HEADER_FLAGS_OFFSET];
  if (flags & ~(LINE_HAS_FOCUS | LINE_HAS_RUBY | (allowDisplay ? LINE_HAS_DISPLAY : 0))) {
    LOG_ERR("TXB", "Deserialization failed: unknown line flags");
    return DecodeResult::Invalid;
  }
  const bool hasFocus = (flags & LINE_HAS_FOCUS) != 0;
  const bool hasAnnotations = (flags & LINE_HAS_RUBY) != 0;
  const bool hasDisplay = (flags & LINE_HAS_DISPLAY) != 0;
  uint16_t textBytes = 0;
  uint16_t paragraphStartWord = 0;
  memcpy(&wc, header.data(), sizeof(wc));
  memcpy(&textBytes, header.data() + HEADER_TEXT_OFFSET, sizeof(textBytes));
  memcpy(&paragraphStartWord, header.data() + HEADER_PARAGRAPH_OFFSET, sizeof(paragraphStartWord));

  // Sanity checks: cap the arena allocation and reject impossible geometry
  // (every word carries at least its NUL terminator).
  if (wc > 10000 || (paragraphStartWord != UINT16_MAX && paragraphStartWord >= wc)) {
    LOG_ERR("TXB", "Deserialization failed: word count %u exceeds maximum", wc);
    return DecodeResult::Invalid;
  }
  if ((wc == 0 && textBytes != 0) || (wc > 0 && textBytes < wc)) {
    LOG_ERR("TXB", "Deserialization failed: bad text size %u for %u words", textBytes, wc);
    return DecodeResult::Invalid;
  }

  TextBlock* block = &output;
  block->numWords = wc;
  block->textBytes = textBytes;
  block->paragraphStartWord = paragraphStartWord;
  block->focusPresent = hasFocus;
  block->displayPresent = hasDisplay;

  if ((hasAnnotations || hasDisplay) && wc == 0) return DecodeResult::Invalid;
  if (hasAnnotations && !allowRuby) return DecodeResult::NeedsSeparate;

  if (hasDisplay) {
    if (!serialization::tryReadPod(file, block->displayBytes) || block->displayBytes == 0) return DecodeResult::Invalid;
    consumed += sizeof(block->displayBytes);
  }
  if (wc > 0) {
    const size_t size = arenaSize(wc, block->focusPresent, textBytes, hasDisplay, block->displayBytes);
    block->arena = makeUniqueNoThrow<uint8_t[]>(size);
    if (!block->arena) {
      LOG_ERR("TXB", "OOM: arena %u bytes", static_cast<uint32_t>(size));
      return DecodeResult::NoMemory;
    }
    if (file.read(block->arena.get(), size) != size) {
      LOG_ERR("TXB", "Deserialization failed: arena read (%u bytes)", static_cast<uint32_t>(size));
      return DecodeResult::Invalid;
    }
    consumed += size;
    block->bindArenaPointers();

    // Validate offsets before anything dereferences wordText(): offset 0 first,
    // strictly increasing, in bounds, and every word NUL-terminated (word i ends
    // at the byte before offset i+1; the last word at the last text byte).
    const uint16_t* textOff = block->textOffArr;
    const char* text = block->textArr;
    if (textOff[0] != 0 || text[textBytes - 1] != '\0') {
      LOG_ERR("TXB", "Deserialization failed: corrupt text layout");
      return DecodeResult::Invalid;
    }
    for (uint16_t i = 1; i < wc; i++) {
      if (textOff[i] <= textOff[i - 1] || textOff[i] >= textBytes || text[textOff[i] - 1] != '\0') {
        LOG_ERR("TXB", "Deserialization failed: corrupt word offset %u", i);
        return DecodeResult::Invalid;
      }
    }
  }

  if (hasDisplay) {
    if (block->displayText()[block->displayBytes - 1] != '\0') return DecodeResult::Invalid;
    for (uint16_t i = 0; i < wc; ++i) {
      const uint16_t off = block->displayOffsets()[i];
      if (off == UINT16_MAX) continue;
      if (off >= block->displayBytes || (off > 0 && block->displayText()[off - 1] != '\0')) {
        return DecodeResult::Invalid;
      }
    }
  }

  if (hasAnnotations) {
    std::string scratch;
    for (uint16_t i = 0; i < wc; ++i) {
      if (!serialization::tryReadString(file, scratch, scratch.max_size())) {
        LOG_ERR("TXB", "Deserialization failed: ruby text");
        return DecodeResult::Invalid;
      }
      if (scratch.empty()) continue;
      if (block->rubyTexts.empty()) block->rubyTexts.resize(wc);
      block->rubyTexts[i] = std::move(scratch);
    }
    if (block->rubyTexts.empty()) return DecodeResult::Invalid;
  }

  // Read the style and following font flag without changing the cache format.
  BlockStyle& blockStyle = block->blockStyle;
  std::array<uint8_t, CACHED_STYLE_BYTES> serializedStyle{};
  const int styleBytesRead = file.read(serializedStyle.data(), serializedStyle.size());
  if (styleBytesRead != static_cast<int>(serializedStyle.size())) {
    LOG_ERR("TXB", "Deserialization failed: line style");
    return DecodeResult::Invalid;
  }
  consumed += serializedStyle.size();
  size_t styleOffset = 0;
  bool validStyleSize = true;
  const auto read = [&](auto& value) {
    if (sizeof(value) > serializedStyle.size() - styleOffset) {
      validStyleSize = false;
      return;
    }
    memcpy(&value, serializedStyle.data() + styleOffset, sizeof(value));
    styleOffset += sizeof(value);
  };
  visitCachedStyle(blockStyle, read);
  uint8_t hasWordFonts = 0;
  read(hasWordFonts);
  if (!validStyleSize || styleOffset != serializedStyle.size()) {
    LOG_ERR("TXB", "Deserialization failed: line style size");
    return DecodeResult::Invalid;
  }
  if (hasWordFonts > 1) {
    LOG_ERR("TXB", "Deserialization failed: bad word font flag %u", hasWordFonts);
    return DecodeResult::Invalid;
  }
  if (hasWordFonts) {
    const size_t size = sizeof(int32_t) * MAX_WORD_FONTS + wc;
    block->wordFontData = makeUniqueNoThrow<uint8_t[]>(size);
    if (!block->wordFontData) {
      LOG_ERR("TXB", "OOM: word fonts %u bytes", static_cast<uint32_t>(size));
      return DecodeResult::NoMemory;
    }
    if (file.read(block->wordFontData.get(), size) != size) {
      LOG_ERR("TXB", "Deserialization failed: word fonts");
      return DecodeResult::Invalid;
    }
    const uint8_t* slots = block->wordFontData.get() + sizeof(int32_t) * MAX_WORD_FONTS;
    for (uint16_t i = 0; i < wc; ++i) {
      const uint8_t slot = slots[i] & ~SMALL_CAPS_SLOT_FLAG;
      int32_t font = 1;
      if (slot > 0 && slot <= MAX_WORD_FONTS) {
        memcpy(&font, block->wordFontData.get() + sizeof(int32_t) * (slot - 1), sizeof(font));
      }
      if (slot > MAX_WORD_FONTS || font == 0) {
        LOG_ERR("TXB", "Deserialization failed: bad word font slot %u", slots[i]);
        return DecodeResult::Invalid;
      }
    }
  }

  return DecodeResult::Success;
}

std::unique_ptr<TextBlock> TextBlock::deserialize(HalFile& file, bool allowDisplay) {
  std::unique_ptr<TextBlock> block(new (std::nothrow) TextBlock());
  if (!block) {
    LOG_ERR("TXB", "OOM: TextBlock");
    return nullptr;
  }
  size_t consumed = 0;
  if (deserializeInto(file, *block, consumed, true, allowDisplay) != DecodeResult::Success) return nullptr;
  return block;
}
