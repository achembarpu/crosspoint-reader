#include <GfxRenderer.h>
#include <TextBuffer.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "blocks/TextBlock.h"

namespace {
class ScopedTempDir {
 public:
  ScopedTempDir() {
    auto pattern = (std::filesystem::temp_directory_path() / "indic-codec-XXXXXX").string();
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    const char* created = mkdtemp(buffer.data());
    if (!created) std::abort();
    directory_ = created;
  }
  ~ScopedTempDir() { std::filesystem::remove_all(directory_); }
  const std::filesystem::path& path() const { return directory_; }

 private:
  std::filesystem::path directory_;
};
std::vector<TextBuffer> forms(std::initializer_list<std::string> input) {
  std::vector<TextBuffer> result(input.size());
  size_t i = 0;
  for (const auto& text : input) EXPECT_TRUE(result[i++].append(text.data(), text.size()));
  return result;
}
constexpr char SHAPED[] = "\xF3\xBE\x80\x80\xF3\xB0\x80\xB9";
}  // namespace

TEST(TextBlockDisplay, RoundTripsRubyFocusAndDisplaySeparately) {
  const auto display = forms({"", SHAPED});
  const std::vector<std::string> words = {"base", "কি"};
  TextBlock block(words, {1, 23}, {EpdFontFamily::REGULAR, EpdFontFamily::BOLD}, {1, 0}, {8, 0}, BlockStyle(),
                  {"ruby", ""}, {}, {}, UINT16_MAX, {display.data(), display.size()});
  ASSERT_TRUE(block.valid());
  const ScopedTempDir temp;
  const auto path = temp.path() / "line.bin";
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    EXPECT_FALSE(block.serialize(out));  // Never publish display text into v78/v79.
    ASSERT_TRUE(block.serialize(out, true));
  }
  {
    HalFile legacy;
    ASSERT_TRUE(legacy.open(path.c_str(), "rb"));
    EXPECT_EQ(TextBlock::deserialize(legacy), nullptr);
  }
  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  const auto restored = TextBlock::deserialize(in, true);
  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->wordCount(), 2);
  EXPECT_STREQ(restored->wordText(0), "base");
  EXPECT_STREQ(restored->wordText(1), "কি");
  EXPECT_EQ(restored->displayForm(0), nullptr);
  EXPECT_STREQ(restored->displayForm(1), SHAPED);
  EXPECT_EQ(restored->focusBoundary(0), 1);
  EXPECT_EQ(restored->getRubyTexts().at(0), "ruby");
}

TEST(TextBlockDisplay, OldRubyDataRemainsReadable) {
  TextBlock block({"base"}, {4}, {EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {"ruby"});
  const ScopedTempDir temp;
  const auto path = temp.path() / "legacy.bin";
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    ASSERT_TRUE(block.serialize(out));
  }
  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  const auto restored = TextBlock::deserialize(in);
  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getRubyTexts().at(0), "ruby");
  EXPECT_EQ(restored->displayForm(0), nullptr);
}

TEST(TextBlockDisplay, RejectsOversizedFormRatherThanDroppingIt) {
  const auto display = forms({std::string(65535, 'x')});
  TextBlock block({"x"}, {0}, {EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {}, {}, {}, UINT16_MAX,
                  {display.data(), display.size()});
  EXPECT_FALSE(block.valid());
}

TEST(TextBlockDisplay, RejectsInvalidDisplayOffset) {
  const auto display = forms({SHAPED});
  TextBlock block({"x"}, {0}, {EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {}, {}, {}, UINT16_MAX,
                  {display.data(), display.size()});
  const ScopedTempDir temp;
  const auto path = temp.path() / "corrupt.bin";
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    ASSERT_TRUE(block.serialize(out, true));
  }
  FILE* f = std::fopen(path.c_str(), "r+b");
  ASSERT_NE(f, nullptr);
  // Header (7 bytes) + display byte count (2) + source range (8) + text offset
  // (2) + x position (2) = display offset. Set it outside the display bytes.
  ASSERT_EQ(std::fseek(f, 21, SEEK_SET), 0);
  const unsigned char bad[] = {0xfe, 0xff};
  ASSERT_EQ(std::fwrite(bad, 1, sizeof(bad), f), sizeof(bad));
  std::fclose(f);
  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  EXPECT_EQ(TextBlock::deserialize(in, true), nullptr);
}

TEST(TextBlockDisplay, PlainLineEncodingDoesNotChangeWhenDisplayIsEnabled) {
  TextBlock block({"ordinary"}, {4}, {EpdFontFamily::REGULAR}, {}, {});
  const ScopedTempDir temp;
  const auto oldPath = temp.path() / "old.bin";
  const auto newPath = temp.path() / "new.bin";
  for (const auto& entry : {std::pair{oldPath, false}, std::pair{newPath, true}}) {
    HalFile out;
    ASSERT_TRUE(out.open(entry.first.c_str(), "wb"));
    ASSERT_TRUE(block.serialize(out, entry.second));
  }
  std::ifstream oldInput(oldPath, std::ios::binary), newInput(newPath, std::ios::binary);
  const std::string oldBytes((std::istreambuf_iterator<char>(oldInput)), {});
  const std::string newBytes((std::istreambuf_iterator<char>(newInput)), {});
  EXPECT_EQ(oldBytes, newBytes);
}

TEST(TextBlockDisplay, RejectsTruncatedDisplayArena) {
  const auto display = forms({SHAPED});
  TextBlock block({"x"}, {0}, {EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {}, {}, {}, UINT16_MAX,
                  {display.data(), display.size()});
  const ScopedTempDir temp;
  const auto path = temp.path() / "truncated.bin";
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    ASSERT_TRUE(block.serialize(out, true));
  }
  // Header and byte count fit, but the arena does not.
  std::filesystem::resize_file(path, 10);
  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  EXPECT_EQ(TextBlock::deserialize(in, true), nullptr);
}

TEST(TextBlockDisplay, RenderUsesTheStoredFormButKeepsLogicalText) {
  const auto display = forms({"shaped"});
  TextBlock block({"logical"}, {0}, {EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {}, {}, {}, UINT16_MAX,
                  {display.data(), display.size()});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  block.render(renderer, 0, 0, 0);
  ASSERT_EQ(renderer.textDraws.size(), 1u);
  EXPECT_EQ(renderer.textDraws[0].text, "shaped");
  EXPECT_STREQ(block.wordText(0), "logical");
  renderer.textDraws.clear();
  renderer.fontCacheScanning = true;
  block.render(renderer, 0, 0, 0);
  ASSERT_EQ(renderer.textDraws.size(), 1u);
  EXPECT_EQ(renderer.textDraws[0].text, "shaped");
}

TEST(TextBlockDisplay, VisitsExactGlyphFacesAndIgnoresEscapedLiterals) {
  // U+FFFFE escapes the following literal U+F0039; it is not glyph ID 57.
  const auto display = forms({SHAPED, "\xF3\xBF\xBF\xBE\xF3\xB0\x80\xB9", "কি", SHAPED});
  TextBlock block({"first", "literal", "reordered", "fallback"}, {0, 10, 20, 30},
                  {EpdFontFamily::BOLD, EpdFontFamily::REGULAR, EpdFontFamily::ITALIC, EpdFontFamily::BOLD_ITALIC},
                  {}, {}, BlockStyle(), {}, {}, {}, UINT16_MAX, {display.data(), display.size()});
  ASSERT_TRUE(block.valid());
  const uint8_t slots[] = {0, 0, 0, 1};
  const int32_t fonts[TextBlock::MAX_WORD_FONTS] = {77, 0, 0};
  ASSERT_TRUE(block.setWordFonts(slots, fonts));
  std::vector<std::pair<int, uint8_t>> seen;
  const auto visit = [](void* context, int id, uint8_t style) {
    static_cast<std::vector<std::pair<int, uint8_t>>*>(context)->emplace_back(id, style);
    return true;
  };
  EXPECT_TRUE(block.visitShapedFaces(42, visit, &seen));
  ASSERT_EQ(seen.size(), 2);
  EXPECT_EQ(seen[0], std::make_pair(42, uint8_t{1}));
  EXPECT_EQ(seen[1], std::make_pair(77, uint8_t{3}));
  seen.clear();
  EXPECT_TRUE(block.hasDisplayForms());
  EXPECT_TRUE(block.visitDisplayFaces(42, visit, &seen));
  ASSERT_EQ(seen.size(), 4);
  EXPECT_EQ(seen[1], std::make_pair(42, uint8_t{0}));
  EXPECT_EQ(seen[3], std::make_pair(77, uint8_t{3}));
  const auto rejectFallback = [](void*, int id, uint8_t) { return id != 77; };
  EXPECT_FALSE(block.visitShapedFaces(42, rejectFallback, nullptr));
}
