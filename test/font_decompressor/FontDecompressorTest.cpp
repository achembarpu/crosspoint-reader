#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include "FontDecompressor.h"
#include "builtinFonts/notosans_16_regular.h"

namespace {
int allocationsBeforeFailure = -1;
}  // namespace

void* fiFontMalloc(size_t size) {
  if (allocationsBeforeFailure == 0) {
    return nullptr;
  }
  if (allocationsBeforeFailure > 0) --allocationsBeforeFailure;
  return std::malloc(size);
}
void fiFontFree(void* ptr) { std::free(ptr); }
extern "C" uint32_t uzlib_adler32(const void*, unsigned int, uint32_t) { std::abort(); }
extern "C" uint32_t uzlib_crc32(const void*, unsigned int, uint32_t) { std::abort(); }

namespace {
std::vector<uint8_t> deflateRaw(const std::vector<uint8_t>& input) {
  z_stream stream{};
  if (deflateInit2(&stream, 9, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK) std::abort();
  std::vector<uint8_t> output(deflateBound(&stream, input.size()));
  stream.next_in = const_cast<uint8_t*>(input.data());
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = output.data();
  stream.avail_out = static_cast<uInt>(output.size());
  if (deflate(&stream, Z_FINISH) != Z_STREAM_END) std::abort();
  output.resize(stream.total_out);
  deflateEnd(&stream);
  return output;
}

struct Fixture {
  std::vector<EpdGlyph> glyphs;
  std::vector<EpdFontGroup> groups;
  std::vector<uint16_t> groupMap;
  std::vector<std::vector<uint8_t>> packed;
  std::vector<uint8_t> compressed;
  EpdUnicodeInterval interval{};
  EpdLigaturePair ligature{};
  EpdFontData font{};

  explicit Fixture(bool interleaved) : glyphs(10), groups(2), groupMap(10), packed(10) {
    std::vector<uint8_t> aligned[2];
    for (size_t i = 0; i < glyphs.size(); ++i) {
      const uint8_t width = static_cast<uint8_t>(1 + i % 7);
      const uint8_t height = static_cast<uint8_t>(1 + i % 3);
      const size_t group = interleaved ? i % 2 : i / 5;
      groupMap[i] = group;
      auto& glyph = glyphs[i];
      glyph.width = width;
      glyph.height = height;
      glyph.dataLength = (width * height + 3) / 4;
      packed[i].assign(glyph.dataLength, 0);
      const size_t stride = (width + 3) / 4;
      const size_t start = aligned[group].size();
      aligned[group].resize(start + stride * height, 0);
      for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
          const uint8_t pixel = (i + y * width + x) % 4;
          aligned[group][start + y * stride + x / 4] |= pixel << (6 - 2 * (x % 4));
          const size_t bit = y * width + x;
          packed[i][bit / 4] |= pixel << (6 - 2 * (bit % 4));
        }
      }
    }
    for (size_t i = 0; i < 2; ++i) {
      const auto bytes = deflateRaw(aligned[i]);
      groups[i] = {static_cast<uint32_t>(compressed.size()), static_cast<uint32_t>(bytes.size()),
                   static_cast<uint32_t>(aligned[i].size()), 5, static_cast<uint32_t>(i * 5)};
      compressed.insert(compressed.end(), bytes.begin(), bytes.end());
    }
    interval = {'A', 'J', 0};
    ligature = {('A' << 16) | 'B', 'J'};
    font.bitmap = compressed.data();
    font.glyph = glyphs.data();
    font.intervals = &interval;
    font.intervalCount = 1;
    font.is2Bit = true;
    font.groups = groups.data();
    font.groupCount = groups.size();
    font.glyphToGroup = interleaved ? groupMap.data() : nullptr;
    font.ligaturePairs = &ligature;
    font.ligaturePairCount = 1;
  }

  void expectGlyph(FontDecompressor& decompressor, size_t index) const {
    const uint8_t* got = decompressor.getBitmap(&font, &glyphs[index], index);
    ASSERT_NE(got, nullptr);
    EXPECT_EQ(std::memcmp(got, packed[index].data(), packed[index].size()), 0) << index;
  }
};

class FontDecompressorTest : public ::testing::Test {
 protected:
  void TearDown() override { allocationsBeforeFailure = -1; }
};

TEST_F(FontDecompressorTest, ExtractsAndFindsContiguousGroupGlyphsAndLigature) {
  Fixture fixture(false);
  FontDecompressor decompressor;
  EXPECT_EQ(decompressor.prewarmCache(&fixture.font, "HGFAAB"), 0);
  EXPECT_EQ(decompressor.getStats().pageGlyphsBytes, 6u * 8u);
  for (size_t i : {7u, 6u, 5u, 0u, 1u, 9u}) fixture.expectGlyph(decompressor, i);
  EXPECT_EQ(decompressor.getStats().cacheHits, 6u);
  fixture.expectGlyph(decompressor, 3);
  EXPECT_EQ(decompressor.getStats().cacheMisses, 1u);
}

TEST_F(FontDecompressorTest, ExtractsInterleavedGroupOffsets) {
  Fixture fixture(true);
  FontDecompressor decompressor;
  EXPECT_EQ(decompressor.prewarmCache(&fixture.font, "JIHGFEDCBA"), 0);
  EXPECT_EQ(decompressor.getStats().pageGlyphsBytes, 10u * 8u);
  for (size_t i = 0; i < 10; ++i) fixture.expectGlyph(decompressor, i);
  EXPECT_EQ(decompressor.getStats().cacheHits, 10u);
}

TEST_F(FontDecompressorTest, ExtractsSparseGlyphsAcrossGroups) {
  for (bool interleaved : {false, true}) {
    for (const char* text : {"HA", "BJ", "G", "IA"}) {
      Fixture fixture(interleaved);
      FontDecompressor decompressor;
      ASSERT_EQ(decompressor.prewarmCache(&fixture.font, text), 0);
      for (const char* ch = text; *ch; ++ch) fixture.expectGlyph(decompressor, *ch - 'A');
      EXPECT_EQ(decompressor.getStats().cacheMisses, 0u);
    }
  }
}

TEST_F(FontDecompressorTest, ExtractsGlyphsWhenContiguousGroupsAreStoredOutOfOrder) {
  Fixture fixture(false);
  std::swap(fixture.groups[0], fixture.groups[1]);
  FontDecompressor decompressor;
  ASSERT_EQ(decompressor.prewarmCache(&fixture.font, "JIGBA"), 0);
  for (size_t i : {9u, 8u, 6u, 1u, 0u}) fixture.expectGlyph(decompressor, i);
  EXPECT_EQ(decompressor.getStats().cacheMisses, 0u);
}

TEST_F(FontDecompressorTest, ExtractsSortedGlyphsAcrossSeveralOutOfOrderGroups) {
  std::vector<EpdGlyph> glyphs(9);
  for (auto& glyph : glyphs) {
    glyph.width = 4;
    glyph.height = 1;
    glyph.dataLength = 1;
  }
  std::vector<EpdFontGroup> groups;
  std::vector<uint8_t> compressed;
  for (uint32_t first : {6u, 0u, 3u}) {
    const auto bytes = deflateRaw(
        {static_cast<uint8_t>(0xa0 + first), static_cast<uint8_t>(0xa1 + first), static_cast<uint8_t>(0xa2 + first)});
    groups.push_back({static_cast<uint32_t>(compressed.size()), static_cast<uint32_t>(bytes.size()), 3, 3, first});
    compressed.insert(compressed.end(), bytes.begin(), bytes.end());
  }
  const EpdUnicodeInterval interval{'A', 'I', 0};
  EpdFontData font{};
  font.bitmap = compressed.data();
  font.glyph = glyphs.data();
  font.intervals = &interval;
  font.intervalCount = 1;
  font.is2Bit = true;
  font.groups = groups.data();
  font.groupCount = groups.size();

  FontDecompressor decompressor;
  ASSERT_EQ(decompressor.prewarmCache(&font, "IGAECDB"), 0);
  for (size_t i : {8u, 6u, 0u, 4u, 2u, 3u, 1u}) {
    const auto* bitmap = decompressor.getBitmap(&font, &glyphs[i], i);
    ASSERT_NE(bitmap, nullptr);
    EXPECT_EQ(*bitmap, 0xa0 + i);
  }
  EXPECT_EQ(decompressor.getStats().cacheHits, 7u);
  EXPECT_EQ(decompressor.getStats().cacheMisses, 0u);
}

TEST_F(FontDecompressorTest, BuiltInEnglishGlyphsMatchFallback) {
  const EpdFontData& font = notosans_16_regular;
  FontDecompressor prewarmed;
  FontDecompressor fallback;
  ASSERT_EQ(prewarmed.prewarmCache(&font, "The quick brown fox jumps over a lazy dog. fish fluffs\xC3\xA9"), 0);
  for (uint32_t cp : {uint32_t('T'), uint32_t('q'), uint32_t('f'), uint32_t('i'), uint32_t('s'), uint32_t(0xe9),
                      uint32_t(0xfb00), uint32_t(0xfb01), uint32_t(0xfb02)}) {
    uint32_t index = 0;
    bool found = false;
    for (uint32_t i = 0; i < font.intervalCount; ++i) {
      const auto& interval = font.intervals[i];
      if (cp >= interval.first && cp <= interval.last) {
        index = interval.offset + cp - interval.first;
        found = true;
        break;
      }
    }
    ASSERT_TRUE(found);
    const auto* warm = prewarmed.getBitmap(&font, &font.glyph[index], index);
    const auto* cold = fallback.getBitmap(&font, &font.glyph[index], index);
    ASSERT_NE(warm, nullptr);
    ASSERT_NE(cold, nullptr);
    EXPECT_EQ(std::memcmp(warm, cold, font.glyph[index].dataLength), 0) << cp;
  }
  EXPECT_EQ(prewarmed.getStats().cacheMisses, 0u);
}

TEST_F(FontDecompressorTest, FallsBackForGroupThatCouldNotBePrewarmed) {
  Fixture fixture(true);
  FontDecompressor decompressor;
  allocationsBeforeFailure = 2;  // Page bitmap and lookup succeed; group buffers fail.
  EXPECT_EQ(decompressor.prewarmCache(&fixture.font, "AB"), 2);
  allocationsBeforeFailure = -1;
  fixture.expectGlyph(decompressor, 0);
  fixture.expectGlyph(decompressor, 1);
  fixture.expectGlyph(decompressor, 9);  // Ligature is also marked unextracted.
  EXPECT_EQ(decompressor.getStats().cacheMisses, 2u);
}

TEST_F(FontDecompressorTest, SortedInputFallsBackForDecreasingAndAliasedGlyphIndices) {
  for (bool interleaved : {false, true}) {
    Fixture fixture(interleaved);
    const EpdUnicodeInterval intervals[] = {{'A', 'C', 0}, {'D', 'F', 1}};
    fixture.font.intervals = intervals;
    fixture.font.intervalCount = 2;
    fixture.font.ligaturePairCount = 0;
    FontDecompressor decompressor;
    EXPECT_EQ(decompressor.prewarmCache(&fixture.font, "AABCDEFF"), 0);
    EXPECT_EQ(decompressor.getStats().pageGlyphsBytes, 4u * 8u);
    for (size_t i = 0; i < 4; ++i) fixture.expectGlyph(decompressor, i);
    EXPECT_EQ(decompressor.getStats().cacheHits, 4u);
  }
}

TEST_F(FontDecompressorTest, InterleavedGroupCapSkipsEarlyGlyphWithoutLosingLaterGlyphs) {
  constexpr uint32_t count = 129;
  std::vector<EpdGlyph> glyphs(count);
  std::vector<EpdFontGroup> groups(count);
  std::vector<uint16_t> groupMap(count);
  const auto compressed = deflateRaw({0xd3});
  for (uint32_t i = 0; i < count; ++i) {
    glyphs[i].width = 4;
    glyphs[i].height = 1;
    glyphs[i].dataLength = 1;
    groups[i] = {0, static_cast<uint32_t>(compressed.size()), 1, 1, i};
    groupMap[i] = i;
  }
  const EpdUnicodeInterval interval{0x400, 0x400 + count - 1, 0};
  EpdFontData font{};
  font.bitmap = compressed.data();
  font.glyph = glyphs.data();
  font.intervals = &interval;
  font.intervalCount = 1;
  font.is2Bit = true;
  font.groups = groups.data();
  font.groupCount = count;
  font.glyphToGroup = groupMap.data();
  std::string text;
  for (uint32_t i = count; i > 0; --i) {
    const uint32_t cp = 0x400 + i - 1;
    text.push_back(static_cast<char>(0xc0 | (cp >> 6)));
    text.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  }
  FontDecompressor decompressor;
  ASSERT_EQ(decompressor.prewarmCache(&font, text.c_str()), 0);
  for (uint32_t i = 1; i < count; ++i) {
    const auto* bitmap = decompressor.getBitmap(&font, &glyphs[i], i);
    ASSERT_NE(bitmap, nullptr);
    ASSERT_EQ(*bitmap, 0xd3);
  }
  EXPECT_EQ(decompressor.getStats().cacheHits, 128u);
  const auto* fallback = decompressor.getBitmap(&font, &glyphs[0], 0);
  ASSERT_NE(fallback, nullptr);
  EXPECT_EQ(*fallback, 0xd3);
  EXPECT_EQ(decompressor.getStats().cacheMisses, 1u);
}

TEST_F(FontDecompressorTest, EmptyAndSingleGlyphInputRemainValid) {
  Fixture fixture(false);
  FontDecompressor decompressor;
  EXPECT_EQ(decompressor.prewarmCache(&fixture.font, ""), 0);
  EXPECT_EQ(decompressor.getStats().pageGlyphsBytes, 0u);
  ASSERT_EQ(decompressor.prewarmCache(&fixture.font, "AAAA"), 0);
  EXPECT_EQ(decompressor.getStats().pageGlyphsBytes, 8u);
  fixture.expectGlyph(decompressor, 0);
}

TEST_F(FontDecompressorTest, SortedAndReverseInputPreserveCapAdmissionAndBitmaps) {
  constexpr size_t count = FontDecompressor::MAX_PAGE_GLYPHS + 2;
  std::vector<EpdGlyph> glyphs(count);
  std::vector<uint8_t> raw(count);
  for (size_t i = 0; i < count; ++i) {
    glyphs[i].width = 4;
    glyphs[i].height = 1;
    glyphs[i].dataLength = 1;
    raw[i] = static_cast<uint8_t>(i);
  }
  const auto compressed = deflateRaw(raw);
  const EpdFontGroup group{0, static_cast<uint32_t>(compressed.size()), static_cast<uint32_t>(raw.size()),
                           static_cast<uint16_t>(count), 0};
  const EpdUnicodeInterval interval{0x400, 0x400 + count - 1, 0};
  EpdFontData font{};
  font.bitmap = compressed.data();
  font.glyph = glyphs.data();
  font.intervals = &interval;
  font.intervalCount = 1;
  font.is2Bit = true;
  font.groups = &group;
  font.groupCount = 1;
  const auto appendCodepoint = [](std::string& out, uint32_t cp) {
    out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  };
  for (bool reverse : {false, true}) {
    std::string text;
    for (size_t i = 0; i < count; ++i) appendCodepoint(text, 0x400 + (reverse ? count - 1 - i : i));
    FontDecompressor decompressor;
    ASSERT_EQ(decompressor.prewarmCache(&font, text.c_str()), 0);
    EXPECT_EQ(decompressor.getStats().pageGlyphsBytes, FontDecompressor::MAX_PAGE_GLYPHS * 8u);
    const size_t excluded = reverse ? 0 : count - 2;
    const uint8_t* scratch = decompressor.getBitmap(&font, &glyphs[excluded], excluded);
    ASSERT_NE(scratch, nullptr);
    EXPECT_EQ(*scratch, raw[excluded]);
    const uint8_t* second = decompressor.getBitmap(&font, &glyphs[excluded + 1], excluded + 1);
    ASSERT_EQ(second, scratch);  // Both excluded glyphs use the same hot-group scratch buffer.
    EXPECT_EQ(*second, raw[excluded + 1]);
    EXPECT_EQ(decompressor.getStats().cacheMisses, 1u);
    for (size_t i = 0; i < count; ++i) {
      const bool expectedCached = reverse ? i >= 2 : i < count - 2;
      if (!expectedCached) continue;
      const uint8_t* bitmap = decompressor.getBitmap(&font, &glyphs[i], i);
      ASSERT_NE(bitmap, nullptr);
      EXPECT_NE(bitmap, scratch);
      EXPECT_EQ(*bitmap, raw[i]);
    }
  }
}

}  // namespace
