#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#include "FtFont.h"
#include "ShapedFontManifest.h"
#include "ShapingTokens.h"
#include "TtfEpdFont.h"
#include "Utf8.h"
#include "esp_heap_caps.h"

namespace {
int failTtfNewAfter = -1;
}
void* operator new(size_t size, const std::nothrow_t&) noexcept {
  if (size == sizeof(TtfEpdFont) && failTtfNewAfter >= 0) {
    if (failTtfNewAfter-- == 0) {
      failTtfNewAfter = -1;
      return nullptr;
    }
  }
  try {
    return ::operator new(size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void operator delete(void* pointer, const std::nothrow_t&) noexcept { ::operator delete(pointer); }

extern "C" void* fiFontMalloc(size_t size) {
  ++ttfTest::allocations;
  auto* block = static_cast<size_t*>(std::malloc(size + sizeof(size_t)));
  if (!block) return nullptr;
  *block = size;
  ttfTest::liveBytes += size;
  return block + 1;
}
extern "C" void* fiFontRealloc(void* ptr, size_t size) {
  if (!ptr) return fiFontMalloc(size);
  auto* oldBlock = static_cast<size_t*>(ptr) - 1;
  const size_t oldSize = *oldBlock;
  auto* newBlock = static_cast<size_t*>(std::realloc(oldBlock, size + sizeof(size_t)));
  if (!newBlock) return nullptr;
  *newBlock = size;
  ttfTest::liveBytes = ttfTest::liveBytes - oldSize + size;
  return newBlock + 1;
}
extern "C" void fiFontFree(void* ptr) {
  if (!ptr) return;
  auto* block = static_cast<size_t*>(ptr) - 1;
  ttfTest::liveBytes -= *block;
  std::free(block);
}

static unsigned long fakeStreamRead(void* ctx, unsigned long, unsigned char* buffer, unsigned long count) {
  auto& failures = *static_cast<int*>(ctx);
  if (failures) {
    --failures;
    return 0;
  }
  if (count) *buffer = 0;
  return count;
}

class TtfCacheTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ttfTest::rasterCalls.fill(0);
    ttfTest::rasterFailures = ttfTest::metricsFailures = ttfTest::initFailures = 0;
    ttfTest::initAttempts = 0;
    ttfTest::kerningFailures = 0;
    ttfTest::largeGlyph = ttfTest::fullBufferGlyph = ttfTest::alwaysFailGlyph = 0;
    ttfTest::probeStreamCmap = false;
    ttfTest::probeStreamInit = ttfTest::probeStreamLigature = false;
    ttfTest::probeStreamRaster = ttfTest::probeStreamKern = false;
    ttfTest::liveBytes = 0;
    ttfTest::allocations = 0;
    ttfTest::freeHeap = 16 * 1024 * 1024;
    static const uint8_t source = 1;
    font.addResidentSource(TtfEpdFont::Regular, &source, 1);
    ASSERT_TRUE(font.load(14, true, 8192, 128));
  }
  const EpdGlyph* glyph(uint32_t cp, EpdFontFamily::Style style = EpdFontFamily::REGULAR) {
    return font.family().getGlyph(cp, style);
  }
  TtfEpdFont font;
};

TEST_F(TtfCacheTest, ReusesGlyphsAcrossScopesAndClearStillInvalidates) {
  ASSERT_TRUE(font.addCoverage("ABC"));
  font.finishRenderScope();
  const auto allocations = ttfTest::allocations;
  ASSERT_TRUE(font.addCoverage("CBA"));
  EXPECT_EQ(ttfTest::allocations, allocations);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 1U);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 1U);
  EXPECT_EQ(ttfTest::rasterCalls['C'], 1U);
  font.clearCache();
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
}

TEST_F(TtfCacheTest, DiscardsRetainedGlyphsBeforeGrowingLookupTables) {
  ASSERT_NE(glyph('X'), nullptr);
  font.finishRenderScope();
  const auto allocations = ttfTest::allocations;
  std::string text;
  for (uint32_t cp = 0x100; cp < 0x140; ++cp) {
    char encoded[4];
    const char* end = utf8AppendCodepoint(encoded, cp);
    text.append(encoded, static_cast<size_t>(end - encoded));
  }
  ASSERT_TRUE(font.addCoverage(text.c_str()));
  EXPECT_EQ(ttfTest::allocations, allocations);
  font.finishRenderScope();
  ASSERT_NE(glyph('X'), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['X'], 2U);
}

TEST_F(TtfCacheTest, RetriesRasterFailureAfterScopeButKeepsSpacingWithinIt) {
  ttfTest::rasterFailures = 1;
  const EpdGlyph* first = glyph('A');
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->dataLength, 0);
  EXPECT_EQ(first->advanceX, 102);
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 1U);
  font.finishRenderScope();
  font.beginRenderFrame();
  const EpdGlyph* retried = glyph('A');
  ASSERT_NE(retried, nullptr);
  EXPECT_GT(retried->dataLength, 0);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
  font.finishRenderScope();
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
}

TEST_F(TtfCacheTest, RetriesMetricsFailureAfterScope) {
  ttfTest::metricsFailures = 1;
  const EpdGlyph* first = glyph('A');
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->advanceX, 96);
  font.finishRenderScope();
  font.beginRenderFrame();
  const EpdGlyph* retried = glyph('A');
  ASSERT_NE(retried, nullptr);
  EXPECT_EQ(retried->advanceX, 102);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
}

TEST_F(TtfCacheTest, PrewarmRetriesGlyphThatFailedDuringMeasurement) {
  ttfTest::rasterFailures = 1;
  const EpdGlyph* measured = glyph('A');
  ASSERT_NE(measured, nullptr);
  EXPECT_EQ(measured->dataLength, 0);
  ASSERT_TRUE(font.addCoverage("A"));
  const EpdGlyph* prewarmed = glyph('A');
  ASSERT_NE(prewarmed, nullptr);
  EXPECT_GT(prewarmed->dataLength, 0);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
}

TEST_F(TtfCacheTest, PrewarmRetriesKerningThatFailedDuringMeasurement) {
  ttfTest::kerningFailures = 1;
  EXPECT_EQ(font.family().getKerning('A', 'B'), 0);
  ASSERT_TRUE(font.addCoverage("AB"));
  EXPECT_EQ(font.family().getKerning('A', 'B'), 16);
}

TEST_F(TtfCacheTest, UnscopedRedrawEventuallyRetriesIncompleteGlyph) {
  ttfTest::rasterFailures = 1;
  const EpdGlyph* first = glyph('A');
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->dataLength, 0);
  const auto advance = first->advanceX;
  for (int lookup = 0; lookup < 100; ++lookup) {
    const auto* same = glyph('A');
    ASSERT_NE(same, nullptr);
    EXPECT_EQ(same->dataLength, 0);
    EXPECT_EQ(same->advanceX, advance);
  }
  EXPECT_EQ(ttfTest::rasterCalls['A'], 1U);
  EXPECT_TRUE(font.beginRenderFrame());
  const EpdGlyph* retried = glyph('A');
  ASSERT_NE(retried, nullptr);
  EXPECT_GT(retried->dataLength, 0);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
}

TEST_F(TtfCacheTest, UnscopedRedrawEventuallyRetriesLazyStyle) {
  ttfTest::initFailures = 4;
  font.addCoverage("BB", TtfEpdFont::Bold);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 0U);
  ttfTest::initFailures = 0;
  for (int redraw = 0; redraw < 35 && ttfTest::rasterCalls['B'] == 0; ++redraw) {
    font.beginRenderFrame();
    font.addCoverage("B", TtfEpdFont::Bold);
  }
  EXPECT_EQ(ttfTest::rasterCalls['B'], 1U);
}

TEST_F(TtfCacheTest, UnusedFailedStyleDoesNotInvalidateEveryFrame) {
  ttfTest::initFailures = 2;
  font.addCoverage("B", TtfEpdFont::Bold);
  EXPECT_TRUE(font.beginRenderFrame());
  for (int frame = 0; frame < 40; ++frame) EXPECT_FALSE(font.beginRenderFrame());
}

TEST_F(TtfCacheTest, RetriesBitmapAllocationAfterScope) {
  ASSERT_NE(glyph('A'), nullptr);
  font.finishRenderScope();
  ttfTest::largeGlyph = 'Z';
  ttfTest::freeHeap = 0;
  const EpdGlyph* first = glyph('Z');
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->dataLength, 0);
  font.finishRenderScope();
  ttfTest::freeHeap = 16 * 1024 * 1024;
  font.beginRenderFrame();
  const EpdGlyph* retried = glyph('Z');
  ASSERT_NE(retried, nullptr);
  EXPECT_GT(retried->dataLength, 0);
  EXPECT_EQ(ttfTest::rasterCalls['Z'], 2U);
}

TEST_F(TtfCacheTest, FailedLookupTableGrowthRequestsFreshLayoutNextFrame) {
  ttfTest::freeHeap = 0;
  ASSERT_TRUE(font.addCoverage("A"));
  EXPECT_EQ(ttfTest::rasterCalls['A'], 1U);
  ttfTest::freeHeap = 16 * 1024 * 1024;
  EXPECT_TRUE(font.beginRenderFrame());
  const EpdGlyph* recovered = glyph('A');
  ASSERT_NE(recovered, nullptr);
  EXPECT_GT(recovered->dataLength, 0);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
}

TEST_F(TtfCacheTest, StreamedCharacterMapReadFailureRetriesButMissingGlyphDoesNot) {
  struct Stream {
    int failures = 0;
  } source;
  const auto read = [](void* ctx, unsigned long, unsigned char* buffer, unsigned long count) -> unsigned long {
    auto& stream = *static_cast<Stream*>(ctx);
    if (stream.failures) {
      --stream.failures;
      return 0;
    }
    if (count) *buffer = 0;
    return count;
  };
  TtfEpdFont streamed;
  streamed.addStreamSource(TtfEpdFont::Regular, read, &source, 128);
  ASSERT_TRUE(streamed.load(14, true, 8192, 128));
  ttfTest::probeStreamCmap = true;
  source.failures = 1;
  ASSERT_TRUE(streamed.addCoverage("A"));
  EXPECT_EQ(ttfTest::rasterCalls['A'], 0U);
  EXPECT_TRUE(streamed.beginRenderFrame());
  ASSERT_TRUE(streamed.addCoverage("A"));
  EXPECT_EQ(ttfTest::rasterCalls['A'], 1U);
  ASSERT_TRUE(streamed.addCoverage("\xF0\x9F\x98\x80"));
  EXPECT_FALSE(streamed.beginRenderFrame());
}

TEST_F(TtfCacheTest, StreamedFallbackCoverageReadFailureRequestsRetry) {
  int failures = 0;
  const auto read = [](void* ctx, unsigned long, unsigned char* buffer, unsigned long count) -> unsigned long {
    auto& remaining = *static_cast<int*>(ctx);
    if (remaining) {
      --remaining;
      return 0;
    }
    if (count) *buffer = 0;
    return count;
  };
  TtfEpdFont streamed;
  streamed.addStreamSource(TtfEpdFont::Regular, read, &failures, 128);
  ASSERT_TRUE(streamed.load(14, true, 8192, 128));
  ttfTest::probeStreamCmap = true;
  failures = 1;
  EXPECT_FALSE(streamed.family().hasCodepoint('A'));
  EXPECT_TRUE(streamed.beginRenderFrame());
  EXPECT_TRUE(streamed.family().hasCodepoint('A'));
}

TEST_F(TtfCacheTest, SizedVariantRetriesItsSharedStreamReadFailure) {
  int failures = 0;
  TtfEpdFont streamed;
  streamed.addStreamSource(TtfEpdFont::Regular, fakeStreamRead, &failures, 128);
  ASSERT_TRUE(streamed.load(14, true, 8192, 128));
  TtfEpdFont variant;
  ASSERT_TRUE(variant.loadVariantOf(streamed, 10, true, 8192, 128));
  ttfTest::probeStreamCmap = true;
  failures = 1;
  ASSERT_TRUE(variant.addCoverage("A"));
  EXPECT_EQ(ttfTest::rasterCalls['A'], 0U);
  EXPECT_TRUE(variant.beginRenderFrame());
  ASSERT_TRUE(variant.addCoverage("A"));
  EXPECT_EQ(ttfTest::rasterCalls['A'], 1U);
}

TEST_F(TtfCacheTest, StreamedFaceSetupAndLigatureReadFailuresCanRetry) {
  int failures = 2;
  TtfEpdFont streamed;
  streamed.addStreamSource(TtfEpdFont::Regular, fakeStreamRead, &failures, 128);
  ttfTest::probeStreamInit = true;
  EXPECT_FALSE(streamed.load(14, true, 8192, 128));
  ttfTest::probeStreamInit = false;
  ttfTest::probeStreamLigature = true;
  failures = 1;
  ASSERT_TRUE(streamed.load(14, true, 8192, 128));
  failures = 6;
  ASSERT_TRUE(streamed.addCoverage("B", TtfEpdFont::Bold));
  EXPECT_EQ(ttfTest::rasterCalls['B'], 0U);
  EXPECT_TRUE(streamed.beginRenderFrame());
  ASSERT_TRUE(streamed.addCoverage("B", TtfEpdFont::Bold));
  EXPECT_EQ(ttfTest::rasterCalls['B'], 1U);
}

TEST_F(TtfCacheTest, StreamedRasterAndKerningReadFailuresRequestRetry) {
  int failures = 0;
  TtfEpdFont streamed;
  streamed.addStreamSource(TtfEpdFont::Regular, fakeStreamRead, &failures, 128);
  ASSERT_TRUE(streamed.load(14, true, 8192, 128));
  ttfTest::probeStreamRaster = true;
  failures = 1;
  ASSERT_TRUE(streamed.addCoverage("A"));
  EXPECT_TRUE(streamed.beginRenderFrame());
  ASSERT_TRUE(streamed.addCoverage("A"));
  EXPECT_GT(streamed.family().getGlyph('A')->dataLength, 0);
  ttfTest::probeStreamKern = true;
  failures = 1;
  EXPECT_EQ(streamed.family().getKerning('A', 'B'), 0);
  bool retry = false;
  for (int frame = 0; frame < 35 && !retry; ++frame) retry = streamed.beginRenderFrame();
  EXPECT_TRUE(retry);
  EXPECT_EQ(streamed.family().getKerning('A', 'B'), 16);
}

TEST_F(TtfCacheTest, CacheEvictionKeepsPendingLayoutRetry) {
  ASSERT_TRUE(font.load(14, true, 8192, 64));
  ttfTest::metricsFailures = 1;
  ASSERT_NE(glyph('A'), nullptr);
  for (uint32_t cp = 0x100; cp < 0x140; ++cp) ASSERT_NE(glyph(cp), nullptr);
  EXPECT_TRUE(font.beginRenderFrame());
  EXPECT_FALSE(font.beginRenderFrame());
}

TEST_F(TtfCacheTest, PersistentRasterFailureBacksOffAcrossFramesAndRecovers) {
  ttfTest::rasterFailures = 10000;
  for (int frame = 0; frame < 100; ++frame) {
    font.beginRenderFrame();
    font.addCoverage("AAAA");
    font.finishRenderScope();
  }
  EXPECT_LE(ttfTest::rasterCalls['A'], 12U);
  ttfTest::rasterFailures = 0;
  for (int frame = 0; frame < 35; ++frame) {
    font.beginRenderFrame();
    font.addCoverage("A");
    const auto* current = glyph('A');
    if (current && current->dataLength) return;
    font.finishRenderScope();
  }
  FAIL() << "glyph did not recover after backoff";
}

TEST_F(TtfCacheTest, DeferredFailedGlyphDoesNotBlockHealthyGlyphs) {
  ttfTest::alwaysFailGlyph = 'A';
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_TRUE(font.beginRenderFrame());
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_FALSE(font.beginRenderFrame());
  const EpdGlyph* healthy = glyph('B');
  ASSERT_NE(healthy, nullptr);
  EXPECT_GT(healthy->dataLength, 0);
  EXPECT_EQ(healthy->advanceX, 102);
  const EpdGlyph* space = glyph(' ');
  ASSERT_NE(space, nullptr);
  EXPECT_EQ(space->advanceX, 102);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 1U);
}

TEST_F(TtfCacheTest, EvictedFailedGlyphKeepsItsAdvanceDuringDeferredFrame) {
  ttfTest::alwaysFailGlyph = 'A';
  const EpdGlyph* failed = glyph('A');
  ASSERT_NE(failed, nullptr);
  const auto expectedAdvance = failed->advanceX;
  EXPECT_TRUE(font.beginRenderFrame());
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_FALSE(font.beginRenderFrame());
  ttfTest::fullBufferGlyph = 'B';
  ASSERT_NE(glyph('B'), nullptr);
  const EpdGlyph* retried = glyph('A');
  ASSERT_NE(retried, nullptr);
  EXPECT_EQ(retried->advanceX, expectedAdvance);
  EXPECT_EQ(retried->dataLength, 0);
}

TEST_F(TtfCacheTest, DeferredTableFailureStillReusesExistingCapacityForNewText) {
  std::string text;
  for (uint32_t cp = 0x100; cp < 0x140; ++cp) {
    char encoded[4];
    const char* end = utf8AppendCodepoint(encoded, cp);
    text.append(encoded, static_cast<size_t>(end - encoded));
  }
  char failed[5] = {};
  utf8AppendCodepoint(failed, 0x140);
  ASSERT_TRUE(font.addCoverage(text.c_str()));
  ttfTest::freeHeap = 0;
  ASSERT_TRUE(font.addCoverage(failed));
  EXPECT_TRUE(font.beginRenderFrame());
  ASSERT_TRUE(font.addCoverage(text.c_str()));
  ASSERT_TRUE(font.addCoverage(failed));
  EXPECT_FALSE(font.beginRenderFrame());
  const auto allocations = ttfTest::allocations;
  const EpdGlyph* healthy = glyph('B');
  ASSERT_NE(healthy, nullptr);
  EXPECT_GT(healthy->dataLength, 0);
  EXPECT_EQ(healthy->advanceX, 102);
  EXPECT_EQ(ttfTest::allocations, allocations);
}

TEST_F(TtfCacheTest, RetriesLazyStyleInitializationInNextScope) {
  ttfTest::initFailures = 4;
  font.addCoverage("B", TtfEpdFont::Bold);
  font.addCoverage("B", TtfEpdFont::Bold);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 0U);
  font.finishRenderScope();
  font.beginRenderFrame();
  ASSERT_NE(glyph('B', EpdFontFamily::BOLD), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 1U);
}

TEST_F(TtfCacheTest, PrewarmRetriesLazyStyleAfterMeasurementFailure) {
  ttfTest::initFailures = 2;
  font.addCoverage("B", TtfEpdFont::Bold);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 0U);
  ASSERT_TRUE(font.addCoverage("B", TtfEpdFont::Bold));
  EXPECT_EQ(ttfTest::rasterCalls['B'], 1U);
}

TEST_F(TtfCacheTest, PersistentStyleFailureUsesBoundedBackoffAndEventuallyRetries) {
  ttfTest::initFailures = 10000;
  const unsigned before = ttfTest::initAttempts;
  for (int scope = 0; scope < 100; ++scope) {
    font.beginRenderFrame();
    font.finishRenderScope();
    font.addCoverage("BBBB", TtfEpdFont::Bold);
    font.finishRenderScope();
  }
  EXPECT_LE(ttfTest::initAttempts - before, 80U);
  ttfTest::initFailures = 0;
  for (int scope = 0; scope < 35 && ttfTest::rasterCalls['B'] == 0; ++scope) {
    font.beginRenderFrame();
    font.finishRenderScope();
    font.addCoverage("B", TtfEpdFont::Bold);
    font.finishRenderScope();
  }
  EXPECT_EQ(ttfTest::rasterCalls['B'], 1U);
}

TEST_F(TtfCacheTest, VariantOnlyRedrawRetriesSharedMasterStyle) {
  TtfEpdFont variant;
  ASSERT_TRUE(variant.loadVariantOf(font, 10, true, 8192, 128));
  ttfTest::initFailures = 4;
  variant.addCoverage("BB", TtfEpdFont::Bold);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 0U);
  ttfTest::initFailures = 0;
  for (int frame = 0; frame < 35 && ttfTest::rasterCalls['B'] == 0; ++frame) {
    font.beginRenderFrame();
    variant.beginRenderFrame();
    variant.addCoverage("B", TtfEpdFont::Bold);
  }
  EXPECT_EQ(ttfTest::rasterCalls['B'], 1U);
}

TEST_F(TtfCacheTest, ReloadAndMemoryPressureInvalidateRetainedGlyphs) {
  ASSERT_NE(glyph('A'), nullptr);
  font.finishRenderScope();
  ASSERT_TRUE(font.load(18, true, 8192, 128));
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
  font.finishRenderScope();
  font.releaseResidentCaches();
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 3U);
}

TEST_F(TtfCacheTest, SizedVariantRetainsItsOwnGlyphsAfterMasterStyleReinitializes) {
  TtfEpdFont variant;
  ASSERT_TRUE(variant.loadVariantOf(font, 10, true, 8192, 128));
  ASSERT_NE(font.family().getGlyph('B', EpdFontFamily::BOLD), nullptr);
  ASSERT_NE(variant.family().getGlyph('B', EpdFontFamily::BOLD), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 2U);
  font.finishRenderScope();
  variant.finishRenderScope();
  font.releaseResidentCaches();
  ASSERT_NE(variant.family().getGlyph('B', EpdFontFamily::BOLD), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 2U);
  ASSERT_NE(font.family().getGlyph('B', EpdFontFamily::BOLD), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['B'], 3U);
}

TEST_F(TtfCacheTest, DiscardsRetainedGlyphsBeforeGrowingBitmapArena) {
  ASSERT_NE(glyph('A'), nullptr);
  font.finishRenderScope();
  const auto allocations = ttfTest::allocations;
  ttfTest::fullBufferGlyph = 'Z';
  const EpdGlyph* large = glyph('Z');
  ASSERT_NE(large, nullptr);
  EXPECT_EQ(large->dataLength, 4096);
  EXPECT_EQ(ttfTest::allocations, allocations);
  font.finishRenderScope();
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
}

TEST_F(TtfCacheTest, UnscopedFrameDoesNotGrowArenaForOldGlyphs) {
  ASSERT_NE(glyph('A'), nullptr);
  font.beginRenderFrame();
  const auto allocations = ttfTest::allocations;
  ttfTest::fullBufferGlyph = 'Z';
  ASSERT_NE(glyph('Z'), nullptr);
  EXPECT_EQ(ttfTest::allocations, allocations);
  ASSERT_NE(glyph('A'), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls['A'], 2U);
}

TEST_F(TtfCacheTest, GlyphAndBitmapStorageRemainWithinConfiguredBounds) {
  for (unsigned page = 0; page < 8; ++page) {
    std::string text;
    for (uint32_t cp = 0x100 + page * 90; cp < 0x100 + (page + 1) * 90; ++cp) {
      char encoded[4];
      const char* end = utf8AppendCodepoint(encoded, cp);
      text.append(encoded, static_cast<size_t>(end - encoded));
    }
    ASSERT_TRUE(font.addCoverage(text.c_str()));
    font.finishRenderScope();
    EXPECT_LE(ttfTest::liveBytes, 8192U + 128U * (sizeof(EpdGlyph) + sizeof(uint32_t) + sizeof(uint16_t)));
  }
  font.releaseResidentCaches();
  EXPECT_EQ(ttfTest::liveBytes, 0U);
}

TEST_F(TtfCacheTest, LiteralPrivateUseAndShapedGlyphFaultSeparately) {
  constexpr uint32_t literal = shaping::GLYPH_TOKEN_BASE + 2;
  const uint32_t shaped = shaping::glyphKey(literal);
  EXPECT_TRUE(font.family().hasCodepoint(literal));
  EXPECT_TRUE(font.family().hasCodepoint(shaped));
  ASSERT_NE(glyph(literal), nullptr);
  ASSERT_NE(glyph(shaped), nullptr);
  EXPECT_EQ(ttfTest::rasterCalls[7], 1u);
  EXPECT_EQ(ttfTest::rasterCalls[2], 1u);
  font.clearCache();
  std::string text;
  utf8AppendCodepoint(literal, text);
  ASSERT_TRUE(font.build(text.c_str(), 0, true));
  ASSERT_TRUE(font.addCoverage(text.c_str()));
  EXPECT_EQ(ttfTest::rasterCalls[7], 2u);
  EXPECT_EQ(ttfTest::rasterCalls[2], 2u);
}

TEST_F(TtfCacheTest, ShapesIndicWithLazyResidentTables) {
  std::ifstream input(std::string(SHAPING_FIXTURE_DIR) + "/NotoSansBengali-Regular.layout", std::ios::binary);
  std::vector<uint8_t> source((std::istreambuf_iterator<char>(input)), {});
  ASSERT_FALSE(source.empty());
  TtfEpdFont indicFont;
  indicFont.addResidentSource(TtfEpdFont::Regular, source.data(), source.size());
  ASSERT_TRUE(indicFont.load(14, true, 8192, 128));
  const auto* data = indicFont.family().getData(EpdFontFamily::REGULAR);
  ASSERT_NE(data->shapeHandler, nullptr);
  TextBuffer output;
  ASSERT_TRUE(data->shapeHandler(data->glyphMissCtx, "কি", &output));
  const auto* cursor = reinterpret_cast<const unsigned char*>(output.c_str());
  shaping::PendingGlyph pending;
  bool found = false;
  while (uint32_t cp = utf8NextCodepoint(&cursor)) {
    if (pending.consume(cp)) continue;
    if (pending.isGlyph(cp) && shaping::glyphTokenId(cp) == 57) found = true;
    pending.reset();
  }
  EXPECT_TRUE(found);
}

TEST_F(TtfCacheTest, ShapingAllocationFailureStopsLayout) {
  std::ifstream input(std::string(SHAPING_FIXTURE_DIR) + "/NotoSansBengali-Regular.layout", std::ios::binary);
  std::vector<uint8_t> source((std::istreambuf_iterator<char>(input)), {});
  ASSERT_FALSE(source.empty());
  TtfEpdFont indicFont;
  indicFont.addResidentSource(TtfEpdFont::Regular, source.data(), source.size());
  ASSERT_TRUE(indicFont.load(14, true, 8192, 128));
  const auto* data = indicFont.family().getData(EpdFontFamily::REGULAR);
  ASSERT_NE(data->shapeHandler, nullptr);
  ComplexShaper::setMemoryBudget(1);
  ComplexShaper::beginMemo();
  TextBuffer output;
  EXPECT_FALSE(data->shapeHandler(data->glyphMissCtx, "কি", &output));
  EXPECT_TRUE(ComplexShaper::layoutFailed());
  ComplexShaper::endMemo();
  ComplexShaper::setMemoryBudget(1024 * 1024);
}

TEST_F(TtfCacheTest, ShapingCoverageReadFailureStopsLayout) {
  int failures = 0;
  TtfEpdFont streamed;
  streamed.addStreamSource(TtfEpdFont::Regular, fakeStreamRead, &failures, 4096);
  ASSERT_TRUE(streamed.load(14, true, 8192, 128));
  const auto* data = streamed.family().getData(EpdFontFamily::REGULAR);
  ASSERT_NE(data->shapeHandler, nullptr);
  ttfTest::probeStreamCmap = true;
  failures = 1;
  ComplexShaper::beginMemo();
  TextBuffer output;
  EXPECT_FALSE(data->shapeHandler(data->glyphMissCtx, "কি", &output));
  EXPECT_TRUE(ComplexShaper::layoutFailed());
  ComplexShaper::endMemo();
  ttfTest::probeStreamCmap = false;
}

TEST_F(TtfCacheTest, ShapedFaceIdentityDetectsSameSizeSourceChange) {
  std::vector<uint8_t> source(4097, 0x52);
  TtfEpdFont changing;
  changing.addResidentSource(TtfEpdFont::Regular, source.data(), source.size());
  ASSERT_TRUE(changing.load(14, true, 8192, 128));
  shapedFontIdentity::Digest before{}, after{};
  ASSERT_TRUE(changing.shapedFaceIdentity(0, before));
  source[2048] ^= 1;
  ASSERT_TRUE(changing.shapedFaceIdentity(0, after));
  EXPECT_NE(before, after);
}

TEST_F(TtfCacheTest, ShapedFaceIdentityLeavesOutputOnStreamFailure) {
  int failures = 0;
  TtfEpdFont streamed;
  streamed.addStreamSource(TtfEpdFont::Regular, fakeStreamRead, &failures, 4096);
  ASSERT_TRUE(streamed.load(14, true, 8192, 128));
  shapedFontIdentity::Digest digest;
  digest.fill(0xa5);
  const auto before = digest;
  failures = 1;
  EXPECT_FALSE(streamed.shapedFaceIdentity(0, digest));
  EXPECT_EQ(digest, before);
}

TEST_F(TtfCacheTest, ShapedFaceIdentityUsesSelectedStyleSourceAndVariantOwner) {
  std::vector<uint8_t> regular(300, 0x11), bold(300, 0x22);
  TtfEpdFont family;
  family.addResidentSource(TtfEpdFont::Regular, regular.data(), regular.size());
  family.addResidentSource(TtfEpdFont::Bold, bold.data(), bold.size());
  ASSERT_TRUE(family.load(14, true, 8192, 128));
  shapedFontIdentity::Digest regularId{}, boldId{}, variantId{};
  ASSERT_TRUE(family.shapedFaceIdentity(TtfEpdFont::Regular, regularId));
  ASSERT_TRUE(family.shapedFaceIdentity(TtfEpdFont::Bold, boldId));
  EXPECT_NE(regularId, boldId);
  TtfEpdFont variant;
  ASSERT_TRUE(variant.loadVariantOf(family, 18, true, 8192, 128));
  ASSERT_TRUE(variant.shapedFaceIdentity(TtfEpdFont::Bold, variantId));
  EXPECT_EQ(variantId, boldId);
}

TEST_F(TtfCacheTest, PreparedShapingMasterReinitializesBeforeReportingIdentity) {
  std::vector<uint8_t> regular(4097, 0x52), bold(4000, 0x62);
  TtfEpdFont current;
  current.addResidentSource(TtfEpdFont::Regular, regular.data(), regular.size());
  current.addResidentSource(TtfEpdFont::Bold, bold.data(), bold.size());
  ASSERT_TRUE(current.load(14, true, 8192, 128));
  const auto* oldData = current.family().getData(EpdFontFamily::REGULAR);
  regular[2048] ^= 1;
  const auto attemptsBefore = ttfTest::initAttempts;
  std::unique_ptr<TtfEpdFont> prepared;
  shapedFontIdentity::Digest regularId{}, boldId{}, expected{};
  ASSERT_TRUE(current.prepareShapedReplacement(TtfEpdFont::Bold, prepared, regularId, boldId));
  ASSERT_NE(prepared, nullptr);
  EXPECT_GE(ttfTest::initAttempts - attemptsBefore, 2);
  EXPECT_EQ(current.family().getData(EpdFontFamily::REGULAR), oldData);
  ASSERT_TRUE(prepared->shapedFaceIdentity(TtfEpdFont::Regular, expected));
  EXPECT_EQ(regularId, expected);
  ASSERT_TRUE(prepared->shapedFaceIdentity(TtfEpdFont::Bold, expected));
  EXPECT_EQ(boldId, expected);
  EXPECT_NE(regularId, boldId);
}

TEST_F(TtfCacheTest, FailedShapingMasterPreparationKeepsExistingOutput) {
  std::vector<uint8_t> source(4097, 0x52);
  TtfEpdFont current;
  current.addResidentSource(TtfEpdFont::Regular, source.data(), source.size());
  ASSERT_TRUE(current.load(14, true, 8192, 128));
  auto previous = std::make_unique<TtfEpdFont>();
  TtfEpdFont* previousPointer = previous.get();
  shapedFontIdentity::Digest regular, style;
  regular.fill(0xa5);
  style.fill(0x5a);
  const auto beforeRegular = regular, beforeStyle = style;
  ttfTest::initFailures = 10;
  EXPECT_FALSE(current.prepareShapedReplacement(0, previous, regular, style));
  EXPECT_EQ(previous.get(), previousPointer);
  EXPECT_EQ(regular, beforeRegular);
  EXPECT_EQ(style, beforeStyle);
  EXPECT_NE(current.family().getData(EpdFontFamily::REGULAR), nullptr);
}

TEST_F(TtfCacheTest, ShapingMasterPreparationRejectsChangesDuringInitialization) {
  struct Stream {
    std::vector<uint8_t> bytes;
    unsigned reads = 0;
    unsigned mutateAt = UINT_MAX;
  };
  Stream stream{std::vector<uint8_t>(4097, 0x52)};
  const auto read = [](void* context, unsigned long offset, unsigned char* output, unsigned long count) {
    auto& source = *static_cast<Stream*>(context);
    if (source.reads++ == source.mutateAt) source.bytes.back() ^= 1;
    if (offset > source.bytes.size() || count > source.bytes.size() - offset) return 0ul;
    if (count) memcpy(output, source.bytes.data() + offset, count);
    return count;
  };
  TtfEpdFont current;
  current.addStreamSource(TtfEpdFont::Regular, read, &stream, stream.bytes.size());
  ASSERT_TRUE(current.load(14, true, 8192, 128));
  stream.reads = 0;
  stream.mutateAt = 18;  // After first complete digest, during second verification.
  std::unique_ptr<TtfEpdFont> prepared;
  shapedFontIdentity::Digest regular, style;
  regular.fill(0xa5);
  style.fill(0x5a);
  const auto beforeRegular = regular, beforeStyle = style;
  EXPECT_FALSE(current.prepareShapedReplacement(0, prepared, regular, style));
  EXPECT_EQ(prepared, nullptr);
  EXPECT_EQ(regular, beforeRegular);
  EXPECT_EQ(style, beforeStyle);
}

TEST_F(TtfCacheTest, ColdFacesResolveEveryRecordedStyleAndFallback) {
  std::array<std::vector<uint8_t>, 4> source;
  for (size_t i = 0; i < source.size(); ++i) source[i].assign(513, static_cast<uint8_t>(0x20 + i));
  std::vector<uint8_t> fallbackBytes(513, 0x71);
  struct Faces {
    TtfEpdFont* primary;
    TtfEpdFont* fallback;
  };
  const auto resolve = [](void* context, int32_t fontId, uint8_t style, shapedFontIdentity::Digest& out) {
    auto& faces = *static_cast<Faces*>(context);
    TtfEpdFont* face = fontId == 41 ? faces.primary : fontId == 42 ? faces.fallback : nullptr;
    return face && face->shapedFaceIdentity(style, out) ? shapedFontManifest::ResolveResult::Available
                                                        : shapedFontManifest::ResolveResult::Unavailable;
  };
  const auto configure = [&](TtfEpdFont& primary, TtfEpdFont& fallback) {
    for (uint8_t style = 0; style < 4; ++style)
      primary.addResidentSource(style, source[style].data(), source[style].size());
    fallback.addResidentSource(0, fallbackBytes.data(), fallbackBytes.size());
    return primary.load(14, true, 8192, 128) && fallback.load(14, true, 8192, 128);
  };
  std::vector<uint8_t> saved;
  {
    TtfEpdFont primary, fallback;
    ASSERT_TRUE(configure(primary, fallback));
    Faces faces{&primary, &fallback};
    shapedFontManifest::Collector collector;
    for (uint8_t style = 0; style < 4; ++style) ASSERT_TRUE(collector.record(41, style, resolve, &faces));
    ASSERT_TRUE(collector.record(42, 2, resolve, &faces));
    const auto write = [](void* ctx, const uint8_t* bytes, size_t count) {
      auto& output = *static_cast<std::vector<uint8_t>*>(ctx);
      output.insert(output.end(), bytes, bytes + count);
      return true;
    };
    ASSERT_TRUE(shapedFontManifest::write(collector, write, &saved));
  }
  // New instances represent a cold reopen, including a separately loaded fallback.
  TtfEpdFont reopened, reopenedFallback;
  ASSERT_TRUE(configure(reopened, reopenedFallback));
  Faces cold{&reopened, &reopenedFallback};
  const auto read = [](void* ctx, uint64_t offset, uint8_t* out, size_t count) {
    auto& bytes = *static_cast<std::vector<uint8_t>*>(ctx);
    if (offset > bytes.size() || count > bytes.size() - offset) return false;
    memcpy(out, bytes.data() + offset, count);
    return true;
  };
  const auto validate = [&] { return shapedFontManifest::validate(read, &saved, 0, saved.size(), resolve, &cold); };
  EXPECT_EQ(validate(), shapedFontManifest::Result::Valid);
  source[2][300] ^= 1;  // Same-size replacement of italic source.
  EXPECT_EQ(validate(), shapedFontManifest::Result::Changed);
  source[2][300] ^= 1;
  fallbackBytes[300] ^= 1;
  EXPECT_EQ(validate(), shapedFontManifest::Result::Changed);
  cold.fallback = nullptr;
  EXPECT_EQ(validate(), shapedFontManifest::Result::Unavailable);
}

TEST_F(TtfCacheTest, ShapingFamilyPreparationIsAtomicAcrossBorrowingVariants) {
  std::vector<uint8_t> source(4097, 0x52);
  TtfEpdFont master, first, second;
  master.addResidentSource(TtfEpdFont::Regular, source.data(), source.size());
  ASSERT_TRUE(master.load(14, true, 8192, 128));
  ASSERT_TRUE(first.loadVariantOf(master, 10, true, 4096, 64));
  ASSERT_TRUE(second.loadVariantOf(master, 18, true, 16384, 256));
  TtfEpdFont* variants[] = {&first, &second};
  std::unique_ptr<TtfEpdFont> replacement, staged[2];
  shapedFontIdentity::Digest regular, style;
  regular.fill(0xa5);
  style.fill(0x5a);
  const auto beforeRegular = regular, beforeStyle = style;
  failTtfNewAfter = 2;  // Master and first variant succeed; second fails.
  EXPECT_FALSE(master.prepareShapedFamily(0, variants, 2, replacement, staged, regular, style));
  EXPECT_EQ(failTtfNewAfter, -1);
  EXPECT_EQ(replacement, nullptr);
  EXPECT_EQ(staged[0], nullptr);
  EXPECT_EQ(staged[1], nullptr);
  EXPECT_EQ(regular, beforeRegular);
  EXPECT_EQ(style, beforeStyle);
  shapedFontIdentity::Digest oldIdentity{};
  EXPECT_TRUE(first.shapedFaceIdentity(0, oldIdentity));
  EXPECT_TRUE(second.shapedFaceIdentity(0, oldIdentity));
  ASSERT_TRUE(master.prepareShapedFamily(0, variants, 2, replacement, staged, regular, style));
  ASSERT_NE(replacement, nullptr);
  ASSERT_NE(staged[0], nullptr);
  ASSERT_NE(staged[1], nullptr);
  shapedFontIdentity::Digest firstIdentity{}, secondIdentity{};
  ASSERT_TRUE(staged[0]->shapedFaceIdentity(0, firstIdentity));
  ASSERT_TRUE(staged[1]->shapedFaceIdentity(0, secondIdentity));
  EXPECT_EQ(firstIdentity, regular);
  EXPECT_EQ(secondIdentity, regular);
}
