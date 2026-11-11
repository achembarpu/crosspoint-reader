#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdlib>
#include <cstring>
#include <vector>

#include "FontDecompressor.h"

namespace {
int allocationsBeforeFailure = -1;
bool failOnlyOnce = false;
}  // namespace

void* fiFontMalloc(size_t size) {
  if (allocationsBeforeFailure == 0) {
    if (failOnlyOnce) allocationsBeforeFailure = -1;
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
  void TearDown() override {
    allocationsBeforeFailure = -1;
    failOnlyOnce = false;
  }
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

TEST_F(FontDecompressorTest, KeepsSuccessfulGroupWhenAnotherFails) {
  Fixture fixture(true);
  FontDecompressor decompressor;
  allocationsBeforeFailure = 2;
  failOnlyOnce = true;
  EXPECT_EQ(decompressor.prewarmCache(&fixture.font, "AB"), 1);
  fixture.expectGlyph(decompressor, 1);
  fixture.expectGlyph(decompressor, 9);
  EXPECT_EQ(decompressor.getStats().cacheHits, 2u);
  fixture.expectGlyph(decompressor, 0);
  EXPECT_EQ(decompressor.getStats().cacheMisses, 1u);
}

TEST_F(FontDecompressorTest, FallsBackAfterDecompressionFailure) {
  Fixture fixture(true);
  FontDecompressor decompressor;
  const uint32_t originalSize = fixture.groups[0].compressedSize;
  fixture.groups[0].compressedSize = 0;
  EXPECT_EQ(decompressor.prewarmCache(&fixture.font, "AB"), 1);
  fixture.expectGlyph(decompressor, 1);
  fixture.expectGlyph(decompressor, 9);
  EXPECT_EQ(decompressor.getStats().cacheHits, 2u);
  fixture.groups[0].compressedSize = originalSize;
  fixture.expectGlyph(decompressor, 0);
  EXPECT_EQ(decompressor.getStats().cacheMisses, 1u);
}

TEST_F(FontDecompressorTest, MaintainsIndependentFontSlotsAndClearsThem) {
  Fixture first(false);
  Fixture second(true);
  FontDecompressor decompressor;
  EXPECT_EQ(decompressor.prewarmCache(&first.font, "AC"), 0);
  EXPECT_EQ(decompressor.prewarmCache(&second.font, "DE"), 0);
  first.expectGlyph(decompressor, 0);
  second.expectGlyph(decompressor, 4);
  decompressor.clearCache();
  EXPECT_EQ(decompressor.prewarmCache(&second.font, "F"), 0);
  second.expectGlyph(decompressor, 5);
}

TEST_F(FontDecompressorTest, AllocationFailureLeavesSlotAvailableForRetry) {
  Fixture fixture(false);
  FontDecompressor decompressor;
  allocationsBeforeFailure = 1;
  EXPECT_EQ(decompressor.prewarmCache(&fixture.font, "A"), 1);
  allocationsBeforeFailure = -1;
  EXPECT_EQ(decompressor.prewarmCache(&fixture.font, "A"), 0);
  fixture.expectGlyph(decompressor, 0);
  EXPECT_EQ(decompressor.getStats().cacheHits, 1u);
}
}  // namespace
