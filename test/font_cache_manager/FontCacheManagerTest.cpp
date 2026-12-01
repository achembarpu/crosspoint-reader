#include <gtest/gtest.h>

#include <cstdlib>
#include <map>
#include <new>
#include <set>

#include "FontCacheManager.h"
#include "FontDecompressor.h"
#include "SdCardFont.h"
#include "TtfEpdFont.h"
#include "Utf8.h"

namespace {

bool countHeapAllocations = false;
size_t heapAllocationCount = 0;

const std::map<int, TtfEpdFont*> kNoTtfFonts;

const SdCardFont::PrewarmCall* findCall(const SdCardFont& font, const uint8_t styleMask) {
  for (int i = 0; i < font.prewarmCallCount; i++) {
    if (font.prewarmCalls[i].styleMask == styleMask) return &font.prewarmCalls[i];
  }
  return nullptr;
}

}  // namespace

void* operator new(const size_t size) {
  if (countHeapAllocations) heapAllocationCount++;
  if (void* allocation = std::malloc(size)) return allocation;
  throw std::bad_alloc();
}

void operator delete(void* allocation) noexcept { std::free(allocation); }

void operator delete(void* allocation, size_t) noexcept { std::free(allocation); }

TEST(FontCacheManagerTest, PrewarmScopeBatchesEachFontAndResolvedStyleSeparately) {
  SdCardFont readerFont;
  SdCardFont fallbackFont;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{-17, &readerFont}, {23, &fallbackFont}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);

  auto scope = manager.createPrewarmScope();
  manager.recordText("A", -17, EpdFontFamily::REGULAR);
  manager.recordText("B", -17, EpdFontFamily::BOLD);
  manager.recordText("C", 23, EpdFontFamily::REGULAR);
  scope.endScanAndPrewarm();

  ASSERT_EQ(2, readerFont.prewarmCallCount);
  const auto* regularCall = findCall(readerFont, 0x01);
  ASSERT_NE(nullptr, regularCall);
  EXPECT_STREQ("A", regularCall->text);
  EXPECT_FALSE(regularCall->accumulate);
  const auto* boldCall = findCall(readerFont, 0x02);
  ASSERT_NE(nullptr, boldCall);
  EXPECT_STREQ("B", boldCall->text);
  EXPECT_FALSE(boldCall->accumulate);

  ASSERT_EQ(1, fallbackFont.prewarmCallCount);
  EXPECT_STREQ("C", fallbackFont.prewarmCalls[0].text);
  EXPECT_EQ(0x01, fallbackFont.prewarmCalls[0].styleMask);
}

TEST(FontCacheManagerTest, PrewarmScopeMergesStylesThatResolveToTheSameSdFontData) {
  SdCardFont font;
  font.resolvedStyles[EpdFontFamily::BOLD] = EpdFontFamily::REGULAR;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);

  auto scope = manager.createPrewarmScope();
  manager.recordText("A", 7, EpdFontFamily::REGULAR);
  manager.recordText("B", 7, EpdFontFamily::BOLD);
  scope.endScanAndPrewarm();

  ASSERT_EQ(1, font.prewarmCallCount);
  EXPECT_STREQ("AB", font.prewarmCalls[0].text);
  EXPECT_EQ(0x01, font.prewarmCalls[0].styleMask);
}

TEST(FontCacheManagerTest, PrewarmScopeMergesBuiltInStylesThatShareFontData) {
  EpdFontData regularData{reinterpret_cast<const void*>(1)};
  EpdFontData boldData{reinterpret_cast<const void*>(1)};
  const EpdFontFamily family(&regularData, &boldData, &regularData, nullptr);
  const std::map<int, EpdFontFamily> builtinFonts{{5, family}};
  const std::map<int, SdCardFont*> noSdFonts;
  FontDecompressor decompressor;
  FontCacheManager manager(builtinFonts, noSdFonts, kNoTtfFonts);
  manager.setFontDecompressor(&decompressor);

  auto scope = manager.createPrewarmScope();
  manager.recordText("A", 5, EpdFontFamily::REGULAR);
  manager.recordText("B", 5, EpdFontFamily::BOLD);
  manager.recordText("C", 5, EpdFontFamily::ITALIC);
  scope.endScanAndPrewarm();

  ASSERT_EQ(2, decompressor.prewarmCallCount);
  const auto& first = decompressor.prewarmCalls[0];
  const auto& second = decompressor.prewarmCalls[1];
  const auto* regularCall = first.fontData == &regularData ? &first : &second;
  const auto* boldCall = first.fontData == &boldData ? &first : &second;
  EXPECT_STREQ("AC", regularCall->text);
  EXPECT_STREQ("B", boldCall->text);
}

TEST(FontCacheManagerTest, PrewarmScopePreservesUniqueMultibyteCodepoints) {
  SdCardFont font;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);

  auto scope = manager.createPrewarmScope();
  manager.recordText("\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80\xC3\xA9", 7, EpdFontFamily::REGULAR);
  scope.endScanAndPrewarm();

  ASSERT_EQ(1, font.prewarmCallCount);
  EXPECT_STREQ("\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80", font.prewarmCalls[0].text);
}

TEST(FontCacheManagerTest, PrewarmScanDoesNotAllocateHeapMemory) {
  SdCardFont font;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);

  heapAllocationCount = 0;
  countHeapAllocations = true;
  auto scope = manager.createPrewarmScope();
  manager.recordText("Repeated text: \xC3\xA9 \xE4\xB8\xAD \xF0\x9F\x98\x80", 7, EpdFontFamily::REGULAR);
  scope.endScanAndPrewarm();
  countHeapAllocations = false;

  EXPECT_EQ(0U, heapAllocationCount);
}

TEST(FontCacheManagerTest, ScanKeepsFirstUniqueGlyphsAtCapacityInCodepointOrder) {
  SdCardFont font;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);
  std::string text;
  for (int i = 599; i >= 0; --i) {
    char encoded[4];
    const char* end = utf8AppendCodepoint(encoded, 0x4e00 + i);
    text.append(encoded, static_cast<size_t>(end - encoded));
  }
  auto scope = manager.createPrewarmScope();
  manager.recordText(text.c_str(), 7, EpdFontFamily::REGULAR);
  manager.recordText(text.c_str(), 7, EpdFontFamily::REGULAR);
  scope.endScanAndPrewarm();

  ASSERT_EQ(1, font.prewarmCallCount);
  EXPECT_EQ(512U * 3, font.prewarmCalls[0].textLength);
  char first[4] = {};
  utf8AppendCodepoint(first, 0x4e00 + 88);
  EXPECT_EQ(0, std::memcmp(first, font.prewarmCalls[0].text, 3));
}

TEST(FontCacheManagerTest, IncrementalPrewarmRequestsAccumulation) {
  SdCardFont font;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);
  manager.prewarmCache(7, "title", 1);
  ASSERT_EQ(1, font.prewarmCallCount);
  EXPECT_TRUE(font.prewarmCalls[0].accumulate);
}

TEST(FontCacheManagerTest, ReleaseCallbackFiresOnReleaseSdFontCaches) {
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> noSdFonts;
  FontCacheManager manager(noBuiltinFonts, noSdFonts, kNoTtfFonts);

  int callbackCallCount = 0;
  manager.setReleaseCallback([](void* ctx) { (*static_cast<int*>(ctx))++; }, &callbackCallCount);

  manager.releaseSdFontCaches();
  EXPECT_EQ(1, callbackCallCount);
}

TEST(FontCacheManagerTest, TtfScopeRetainsGlyphsButExplicitClearAndReleaseStillWork) {
  TtfEpdFont ttf;
  EpdFontData regularData{};
  EpdFontData boldData{};
  const EpdFontFamily family(&regularData, &boldData, nullptr, nullptr);
  const std::map<int, EpdFontFamily> fonts{{5, family}};
  const std::map<int, SdCardFont*> noSdFonts;
  const std::map<int, TtfEpdFont*> ttfFonts{{5, &ttf}};
  FontCacheManager manager(fonts, noSdFonts, ttfFonts);
  EXPECT_EQ(manager.fontRetryGeneration(), 0U);
  ttf.retryNextFrame = true;
  manager.beginRenderFrame();
  EXPECT_EQ(manager.fontRetryGeneration(), 1U);
  ttf.retryNextFrame = false;
  manager.beginRenderFrame();
  EXPECT_EQ(manager.fontRetryGeneration(), 1U);
  {
    auto scope = manager.createPrewarmScope();
    manager.recordText("A", 5, EpdFontFamily::BOLD);
    scope.endScanAndPrewarm();
    EXPECT_EQ(ttf.prewarms, 1U);
    EXPECT_EQ(ttf.lastStyle, 1);
    EXPECT_EQ(ttf.clears, 0U);
  }
  EXPECT_EQ(ttf.scopeFinishes, 2U);
  manager.clearCache();
  manager.releaseSdFontCaches();
  EXPECT_EQ(ttf.clears, 1U);
  EXPECT_EQ(ttf.releases, 1U);
}

TEST(FontCacheManagerTest, InterruptedIdlePrewarmConsumesItsScanAndKeepsWarmedGlyphs) {
  TtfEpdFont ttf;
  EpdFontData regularData{};
  EpdFontData boldData{};
  const EpdFontFamily family(&regularData, &boldData, nullptr, nullptr);
  const std::map<int, EpdFontFamily> fonts{{5, family}};
  const std::map<int, SdCardFont*> noSdFonts;
  const std::map<int, TtfEpdFont*> ttfFonts{{5, &ttf}};
  FontCacheManager manager(fonts, noSdFonts, ttfFonts);
  {
    auto scope = manager.createPrewarmScope();
    manager.recordText("A", 5, EpdFontFamily::REGULAR);
    manager.recordText("BCD", 5, EpdFontFamily::BOLD);
    const auto shouldYield = [](const void* context) {
      return static_cast<const TtfEpdFont*>(context)->warmedGlyphs == 1;
    };
    EXPECT_FALSE(scope.endScanAndPrewarm(shouldYield, &ttf));
    EXPECT_FALSE(manager.isScanning());
  }
  EXPECT_EQ(ttf.prewarms, 1U);
  EXPECT_EQ(ttf.warmedGlyphs, 1U);
  EXPECT_EQ(ttf.clears, 0U);
  {
    auto scope = manager.createPrewarmScope();
    manager.recordText("E", 5, EpdFontFamily::REGULAR);
    EXPECT_TRUE(scope.endScanAndPrewarm());
  }
  EXPECT_EQ(ttf.prewarms, 2U);
  EXPECT_EQ(ttf.warmedGlyphs, 2U);
}

#include "PublisherFontRegistry.h"

TEST(PublisherFontRegistry, KeepsExactGenerationAndRefusesOccupiedIds) {
  PublisherFontRegistry::Generation generation{};
  generation[0] = 1;
  PublisherFontRegistry registry(generation);
  EpdFontFamily family;
  TtfEpdFont first, second;
  const int id = publisherFontIds::make(1, 24);
  ASSERT_NE(id, 0);
  EXPECT_EQ(registry.insert(id, &first, family, true), PublisherFontRegistry::Result::Occupied);
  EXPECT_EQ(registry.find(generation, id), nullptr);
  EXPECT_EQ(registry.insert(id, &first, family, false), PublisherFontRegistry::Result::Inserted);
  EXPECT_EQ(registry.insert(id, &second, family, false), PublisherFontRegistry::Result::Occupied);
  EXPECT_EQ(registry.insert(id, &first, family, false), PublisherFontRegistry::Result::AlreadyOwned);
  EXPECT_EQ(registry.insert(id, &first, family, true), PublisherFontRegistry::Result::Occupied);
  auto other = generation;
  other[15] = 1;
  EXPECT_EQ(registry.find(other, id), nullptr);
  ASSERT_NE(registry.find(generation, id), nullptr);
  EXPECT_EQ(registry.find(generation, id)->owner, &first);
  EXPECT_FALSE(registry.remove(id, &second));
  EXPECT_TRUE(registry.remove(id, &first));
  EXPECT_EQ(registry.find(generation, id), nullptr);
}

TEST(PublisherFontRegistry, IsBoundedAndDoesNotEvictOrAllocate) {
  PublisherFontRegistry::Generation generation{};
  generation[15] = 1;
  PublisherFontRegistry registry(generation);
  EpdFontFamily family;
  TtfEpdFont fonts[PublisherFontRegistry::CAPACITY + 1];
  struct ResetHeapCounter { ~ResetHeapCounter() { countHeapAllocations = false; } } reset;
  countHeapAllocations = true;
  heapAllocationCount = 0;
  for (size_t i = 0; i < PublisherFontRegistry::CAPACITY; ++i) {
    ASSERT_EQ(registry.insert(publisherFontIds::make(i + 1, 24), &fonts[i], family, false),
              PublisherFontRegistry::Result::Inserted);
  }
  EXPECT_EQ(registry.insert(publisherFontIds::make(PublisherFontRegistry::CAPACITY + 1, 24),
                            &fonts[PublisherFontRegistry::CAPACITY], family, false), PublisherFontRegistry::Result::Full);
  EXPECT_NE(registry.find(generation, publisherFontIds::make(1, 24)), nullptr);
  EXPECT_EQ(heapAllocationCount, 0u);
}

TEST(PublisherFontRegistry, RejectsInvalidIdsAndUnboundGeneration) {
  PublisherFontRegistry::Generation generation{};
  PublisherFontRegistry registry(generation);
  EpdFontFamily family;
  TtfEpdFont font;
  EXPECT_EQ(registry.insert(publisherFontIds::make(1, 24), &font, family, false), PublisherFontRegistry::Result::Invalid);
  generation[0] = 1;
  PublisherFontRegistry bound(generation);
  EXPECT_EQ(bound.insert(publisherFontIds::make(1, 24), nullptr, family, false), PublisherFontRegistry::Result::Invalid);
  EXPECT_EQ(bound.insert(publisherFontIds::PREFIX | 0x007f, &font, family, false), PublisherFontRegistry::Result::Invalid);
  EXPECT_EQ(publisherFontIds::make(0, 24), 0);
  EXPECT_EQ(publisherFontIds::make(1, 73), 0);
}

TEST(PublisherFontRegistry, AllSupportedFamilySizeIdsRemainDistinct) {
  std::set<int> ids;
  for (uint8_t family = 1; family <= 64; ++family) {
    for (uint8_t size = 6; size <= 72; ++size) {
      const int id = publisherFontIds::make(family, size);
      EXPECT_TRUE(publisherFontIds::valid(id));
      EXPECT_EQ(publisherFontIds::family(id), family);
      EXPECT_EQ(publisherFontIds::pointSize(id), size);
      EXPECT_TRUE(ids.insert(id).second);
    }
  }
  EXPECT_EQ(ids.size(), 64u * 67u);
}
