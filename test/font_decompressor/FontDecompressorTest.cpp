#include <EpdFont.h>
#include <EpdFontFamily.h>
#include <FontDecompressor.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdlib>
#include <cstring>
#include <vector>

// Vendored uzlib lacks checksum sources; font groups are raw DEFLATE and never call them.
extern "C" uint32_t uzlib_adler32(const void*, unsigned int, uint32_t) { std::abort(); }
extern "C" uint32_t uzlib_crc32(const void*, unsigned int, uint32_t) { std::abort(); }

namespace {

// Byte-aligned 2-bit rows, as fontconvert stores them before DEFLATE. Each glyph
// is 5x1, so a row spans two bytes and getBitmap must repack it.
constexpr uint8_t kAligned[] = {0x11, 0x40, 0x22, 0x80, 0x33, 0xC0};

std::vector<uint8_t> rawDeflate(const uint8_t* data, size_t size) {
  z_stream zs{};
  EXPECT_EQ(deflateInit2(&zs, 9, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY), Z_OK);
  std::vector<uint8_t> out(deflateBound(&zs, size));
  zs.next_in = const_cast<uint8_t*>(data);
  zs.avail_in = size;
  zs.next_out = out.data();
  zs.avail_out = out.size();
  EXPECT_EQ(deflate(&zs, Z_FINISH), Z_STREAM_END);
  out.resize(zs.total_out);
  deflateEnd(&zs);
  return out;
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
      const auto bytes = rawDeflate(aligned[i].data(), aligned[i].size());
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

class FontDecompressorTest : public ::testing::Test {};

TEST_F(FontDecompressorTest, SortedInputFallsBackForDecreasingAndAliasedGlyphIndices) {
  Fixture fixture(false);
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
  const auto compressed = rawDeflate(raw.data(), raw.size());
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

// Compact records decode into caller scratch, so getBitmap cannot recover the glyph
// index from the pointer. The index must come from the lookup that found the glyph,
// including when the glyph is served by a family's fallback font.
TEST(FontDecompressor, CompactCompressedGlyphsUseTheLookupIndex) {
  const auto compressed = rawDeflate(kAligned, sizeof(kAligned));
  const EpdBuiltinGlyph glyphs[] = {{5, 1, 80, 0, 1, 0}, {5, 1, 80, 0, 1, 2}, {5, 1, 80, 0, 1, 4}};
  const EpdUnicodeInterval intervals[] = {{'A', 'C', 0}};
  const EpdFontGroup groups[] = {{0, static_cast<uint32_t>(compressed.size()), sizeof(kAligned), 3, 0}};
  EpdFontData builtinData{};
  builtinData.bitmap = compressed.data();
  builtinData.builtinGlyphs = glyphs;
  builtinData.intervals = intervals;
  builtinData.intervalCount = 1;
  builtinData.is2Bit = true;
  builtinData.groups = groups;
  builtinData.groupCount = 1;
  const EpdFont builtinFont(&builtinData);
  const EpdFontFamily builtin(12, &builtinFont);

  // The primary face only covers 'A', so 'B' and 'C' come from the built-in fallback.
  const EpdGlyph customGlyphs[] = {{5, 1, 80, 0, 1, 2, 0}};
  const EpdUnicodeInterval customIntervals[] = {{'A', 'A', 0}};
  const uint8_t customBitmap[] = {0xFF, 0xC0};
  EpdFontData customData{};
  customData.bitmap = customBitmap;
  customData.glyph = customGlyphs;
  customData.intervals = customIntervals;
  customData.intervalCount = 1;
  customData.is2Bit = true;
  const EpdFont customFont(&customData);
  EpdFontFamily family(12, &customFont);
  family.setGlyphFallback(&builtin);

  FontDecompressor fd;
  ASSERT_TRUE(fd.init());
  const uint8_t expected[][2] = {{0x22, 0x80}, {0x33, 0xC0}};
  for (int pass = 0; pass < 2; pass++) {
    // Pass 0 decompresses through the hot group; pass 1 reads the page buffer.
    if (pass == 1) ASSERT_EQ(fd.prewarmCache(&builtinData, "BC"), 0);
    for (uint32_t i = 0; i < 2; i++) {
      EpdGlyph scratch;
      GlyphBitmapSource source;
      const EpdGlyph* glyph = family.getGlyph('B' + i, scratch, EpdFontFamily::REGULAR, &source);
      ASSERT_EQ(glyph, &scratch);
      ASSERT_EQ(source.font, &builtinData);
      EXPECT_EQ(source.index, i + 1);
      EXPECT_EQ(glyph->dataLength, 2);
      const uint8_t* bitmap = fd.getBitmap(source.font, glyph, source.index);
      ASSERT_NE(bitmap, nullptr);
      EXPECT_EQ(bitmap[0], expected[i][0]) << "pass " << pass << " glyph " << i;
      EXPECT_EQ(bitmap[1], expected[i][1]) << "pass " << pass << " glyph " << i;
    }
  }
}
