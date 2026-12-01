#include <PublisherFontPrepass.h>
#include <gtest/gtest.h>
#include <esp_rom_crc.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "CssParser.h"
#include "CssExactAncestors.h"
#include "CssCacheTransaction.h"

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxRules = 1500;
constexpr size_t kMaxUniqueStyles = 256;
constexpr size_t kCachePrefixBytes = sizeof(uint8_t) * 2 + sizeof(uint16_t) + 16;
constexpr size_t kCacheHeaderBytes = kCachePrefixBytes + sizeof(uint32_t);
constexpr size_t kStyleEnumPrefixBytes = 5;
constexpr size_t kStyleLengthFieldCount = 12;
constexpr size_t kStyleLengthBytes = sizeof(decltype(CssLength::value)) + sizeof(uint8_t);

class CssParserTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    directory_ = fs::temp_directory_path() / "crosspoint_css_parser_test" / info->name();
    fs::remove_all(directory_);
    fs::create_directories(directory_);
    Storage.clearFailures();
  }

  void TearDown() override {
    Storage.clearFailures();
    fs::remove_all(directory_);
  }

  std::string cachePath() const { return directory_.string(); }
  fs::path cacheFile() const { return directory_ / "css_rules.cache"; }
  fs::path cacheTempFile() const { return directory_ / "css_rules.cache.tmp"; }
  fs::path cacheBackupFile() const { return directory_ / "css_rules.cache.bak"; }
  fs::path receiptFile() const { return directory_ / "css_rules.cache.intent"; }
  fs::path stageFile() const { return directory_ / "css_rules.cache.stage"; }
  fs::path previousFile() const { return directory_ / "css_rules.cache.previous"; }

  std::vector<uint8_t> readCache() const {
    std::ifstream input(cacheFile(), std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  }

  void writeCache(const std::vector<uint8_t>& original, bool repairChecksum = true) const {
    auto bytes = original;
    if (repairChecksum && bytes.size() >= kCacheHeaderBytes && bytes[0] == CssParser::CSS_CACHE_VERSION) {
      uint32_t crc = esp_rom_crc32_le(0, bytes.data(), kCachePrefixBytes);
      crc = esp_rom_crc32_le(crc, bytes.data() + kCacheHeaderBytes, bytes.size() - kCacheHeaderBytes);
      memcpy(bytes.data() + kCachePrefixBytes, &crc, sizeof(crc));
    }
    std::ofstream output(cacheFile(), std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }

  CssParser::ParseResult loadCss(CssParser& parser, const std::string& css) const {
    const fs::path sourcePath = directory_ / "input.css";
    std::ofstream output(sourcePath, std::ios::binary);
    output.write(css.data(), static_cast<std::streamsize>(css.size()));
    output.close();

    HalFile source;
    EXPECT_TRUE(HalStorage::getInstance().openFileForRead("TST", sourcePath.string(), source));
    return parser.loadFromStream(source);
  }

  fs::path directory_;
};

TEST_F(CssParserTest, StreamingChunksPreserveParserStateAndPreviousCacheOnFailure) {
  const std::string source = "/* comment */ .a { font-weight: bold; } .b { font-style: italic; }";
  struct Chunks { const std::string* data; size_t width; bool fail; };
  auto produce = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& chunks = *static_cast<Chunks*>(raw);
    for (size_t i = 0; i < chunks.data->size(); i += chunks.width) {
      const size_t count = std::min(chunks.width, chunks.data->size() - i);
      if (!consume(context, reinterpret_cast<const uint8_t*>(chunks.data->data() + i), count)) return false;
      if (chunks.fail && i > 0) return false;
    }
    return true;
  };
  for (size_t width : {1u, 2u, 7u, 512u}) {
    CssParser parser(cachePath());
    Chunks chunks{&source, width, false};
    ASSERT_EQ(parser.loadFromChunks(produce, &chunks), CssParser::ParseResult::Complete) << width;
    EXPECT_EQ(parser.resolveStyle("p", "a").fontWeight, CssFontWeight::Bold);
    EXPECT_EQ(parser.resolveStyle("p", "b").fontStyle, CssFontStyle::Italic);
  }
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".saved { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto saved = readCache();
  Chunks interrupted{&source, 7, true};
  EXPECT_EQ(parser.loadFromChunks(produce, &interrupted), CssParser::ParseResult::Error);
  EXPECT_EQ(readCache(), saved);
  HalFile file;
  ASSERT_TRUE(Storage.openFileForRead("TST", (directory_ / "input.css").string(), file));
  HalFile::failNextRead = true;
  EXPECT_EQ(parser.loadFromStream(file), CssParser::ParseResult::Error);
  EXPECT_EQ(readCache(), saved);
  parser.clear();
  Chunks retry{&source, 2, false};
  ASSERT_EQ(parser.loadFromChunks(produce, &retry), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  EXPECT_NE(readCache(), saved);
  EXPECT_EQ(parser.resolveStyle("p", "b").fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, ResolvesCaseInsensitiveCascadeAndRepeatedSelectors) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    "P { text-align: center; }\n"
                    ".Note { font-weight: bold; text-align: right; }\n"
                    "p.note { font-style: italic; text-align: justify; }\n"
                    ".note { margin-top: 2em; }\n"),
            CssParser::ParseResult::Complete);

  EXPECT_EQ(parser.ruleCount(), 4u);
  const CssStyle style = parser.resolveStyle("p", "NOTE");
  EXPECT_EQ(style.textAlign, CssTextAlign::Justify);
  EXPECT_EQ(style.fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
  ASSERT_TRUE(style.hasMarginTop());
  EXPECT_FLOAT_EQ(style.marginTop.value, 2.0f);
  EXPECT_EQ(style.marginTop.unit, CssUnit::Em);
}

TEST_F(CssParserTest, DeduplicatedStylesReachTheBoundedRuleCap) {
  CssParser parser(cachePath());
  std::string css;
  for (size_t i = 0; i < kMaxRules + 20; ++i) {
    css += ".class-" + std::to_string(i) + " { font-weight: bold; text-indent: 1.5em; }\n";
  }

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), kMaxRules);
  EXPECT_EQ(parser.resolveStyle("div", "class-1499").fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(parser.resolveStyle("div", "class-1500").hasFontWeight());
}

TEST_F(CssParserTest, CascadeUpdatesContinueAfterRuleCap) {
  CssParser parser(cachePath());
  std::string css;
  for (size_t i = 0; i < kMaxRules + 20; ++i) {
    css += ".class-" + std::to_string(i) + " { font-weight: bold; }\n";
  }
  css += ".class-1499 { font-style: italic; }\n";

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), kMaxRules);
  const CssStyle style = parser.resolveStyle("div", "class-1499");
  EXPECT_EQ(style.fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, UniqueStyleCapStopsWithoutCorruptingAcceptedRules) {
  CssParser parser(cachePath());
  std::string css;
  for (size_t i = 0; i < kMaxUniqueStyles + 20; ++i) {
    css += ".unique-" + std::to_string(i) + " { text-indent: " + std::to_string(i + 1) + "px; }\n";
  }

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), kMaxUniqueStyles);
  EXPECT_FLOAT_EQ(parser.resolveStyle("p", "unique-255").textIndent.value, 256.0f);
  EXPECT_FALSE(parser.resolveStyle("p", "unique-256").hasTextIndent());
}

TEST_F(CssParserTest, DistinctLengthsAndOtherPropertiesRemainDistinctAfterInterning) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    ".a { margin-top: 2px; font-weight: bold; }\n"
                    ".b { margin-top: 2em; font-weight: bold; }\n"
                    ".c { margin-top: 2px; font-weight: normal; }\n"
                    ".d { margin-top: 2px; font-weight: bold; }\n"
                    ".e { font-size: 2em; }\n"
                    ".f { font-size: 3em; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  for (const CssParser* parser : {&writer, &reader}) {
    const auto a = parser->resolveStyle("p", "a");
    const auto b = parser->resolveStyle("p", "b");
    const auto c = parser->resolveStyle("p", "c");
    const auto d = parser->resolveStyle("p", "d");
    EXPECT_EQ(a.marginTop.unit, CssUnit::Pixels);
    EXPECT_EQ(b.marginTop.unit, CssUnit::Em);
    EXPECT_EQ(c.fontWeight, CssFontWeight::Normal);
    EXPECT_EQ(d.fontWeight, CssFontWeight::Bold);
    EXPECT_FLOAT_EQ(parser->resolveStyle("p", "e").fontSize.value, 2.0f);
    EXPECT_FLOAT_EQ(parser->resolveStyle("p", "f").fontSize.value, 3.0f);
  }
}

TEST_F(CssParserTest, RepeatedOverridesReuseAnUnsharedStyleSlot) {
  CssParser parser(cachePath());
  std::string css;
  for (size_t i = 0; i < kMaxUniqueStyles + 20; ++i) {
    css += ".same { text-indent: " + std::to_string(i + 1) + "px; }\n";
  }

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 1u);
  EXPECT_FLOAT_EQ(parser.resolveStyle("p", "same").textIndent.value, static_cast<float>(kMaxUniqueStyles + 20));
}

TEST_F(CssParserTest, OversizedSelectorGroupMarksParsePartialAndSkipsRule) {
  CssParser parser(cachePath());
  const std::string css = "." + std::string(1100, 'a') +
                          " { font-weight: bold; }\n"
                          ".valid { font-style: italic; }\n";

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), 1u);
  EXPECT_EQ(parser.resolveStyle("span", "valid").fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, OversizedDeclarationMarksParsePartialAndKeepsFollowingDeclarations) {
  CssParser parser(cachePath());
  const std::string css = ".long { font-weight: " + std::string(1100, 'x') + "; font-style: italic; }\n";

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), 1u);
  const CssStyle style = parser.resolveStyle("span", "long");
  EXPECT_FALSE(style.hasFontWeight());
  EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, IncompleteInputMarksParsePartial) {
  for (const char* css : {".a { font-weight: bold;", "@media screen {", "/* unfinished", ".unfinished"}) {
    CssParser parser(cachePath());
    EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial) << css;
  }
}

TEST_F(CssParserTest, CanonicalCacheRoundTripPreservesStyles) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "p { text-align: justify; margin-top: 2em; }\n"
                    ".bold { font-weight: bolder; }\n"
                    ".hidden { display: none; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Complete);

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(reader.ruleCount(), writer.ruleCount());
  EXPECT_EQ(reader.resolveStyle("span", "bold").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(reader.resolveStyle("div", "hidden").display, CssDisplay::None);
  const CssStyle paragraph = reader.resolveStyle("p", "");
  EXPECT_EQ(paragraph.textAlign, CssTextAlign::Justify);
  EXPECT_FLOAT_EQ(paragraph.marginTop.value, 2.0f);
}

TEST_F(CssParserTest, FontInheritanceSurvivesCascadeAndCacheRoundTrip) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "p { font-weight:bold; font-style:italic; }"
                    "#inherited { font-weight:inherit; font-style:INHERIT; }"
                    ".inherited { font-weight:normal; font-style:normal; }"
                    ".last { font-weight:bold; font-weight:inherit; font-style:italic; font-style:inherit; }"
                    ".normal { font-weight:inherit; font-weight:normal; font-style:inherit; font-style:normal; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  for (const auto* parser : {&writer, &reader}) {
    for (const auto style : {parser->resolveStyle("p", "inherited", "inherited"), parser->resolveStyle("p", "last")}) {
      EXPECT_TRUE(style.hasFontStyle());
      EXPECT_TRUE(style.hasFontWeight());
      EXPECT_EQ(style.fontStyle, CssFontStyle::Inherit);
      EXPECT_EQ(style.fontWeight, CssFontWeight::Inherit);
    }
    const auto normal = parser->resolveStyle("p", "normal");
    EXPECT_EQ(normal.fontStyle, CssFontStyle::Normal);
    EXPECT_EQ(normal.fontWeight, CssFontWeight::Normal);
  }
  const auto inlineStyle = CssParser::parseInlineStyle("font-weight:bold;font-weight:inherit;font-style:inherit");
  EXPECT_EQ(inlineStyle.fontWeight, CssFontWeight::Inherit);
  EXPECT_EQ(inlineStyle.fontStyle, CssFontStyle::Inherit);
}

TEST_F(CssParserTest, FontInheritanceCacheRejectsOldVersion) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, "p{font-weight:inherit;font-style:inherit}"), CssParser::ParseResult::Complete);
  for (const bool complete : {false, true}) {
    ASSERT_TRUE(writer.saveToCache(complete));
    auto bytes = readCache();
    ASSERT_FALSE(bytes.empty());
    bytes[0] = CssParser::CSS_CACHE_VERSION - 2;
    writeCache(bytes);
    CssParser reader(cachePath());
    EXPECT_EQ(reader.inspectCache(), CssParser::CacheStatus::Invalid);
    EXPECT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  }
}

TEST_F(CssParserTest, PartialCacheIsValidatedDuringInspection) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(false));
  ASSERT_EQ(writer.inspectCache(), CssParser::CacheStatus::Partial);

  const auto size = fs::file_size(cacheFile());
  fs::resize_file(cacheFile(), size - 1);
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Invalid);
}

TEST_F(CssParserTest, CompleteCacheIsValidatedDuringInspection) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  const auto size = fs::file_size(cacheFile());
  fs::resize_file(cacheFile(), size - 1);
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Invalid);

  CssParser reader(cachePath());
  EXPECT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  EXPECT_TRUE(reader.empty());
}

TEST_F(CssParserTest, FailedStageSyncNeverPromotesUnsyncedCss) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto old = readCache();
  parser.clear();
  ASSERT_EQ(loadCss(parser, ".replacement { font-style: italic; }"), CssParser::ParseResult::Complete);
  HalFile::syncsBeforeFailure = 1;  // Receipt sync succeeds; stage sync fails.
  EXPECT_FALSE(parser.saveToCache(true));
  EXPECT_EQ(readCache(), old);
  EXPECT_TRUE(fs::exists(receiptFile()));
  EXPECT_TRUE(fs::exists(stageFile()));
  CssParser restarted(cachePath());
  EXPECT_EQ(restarted.inspectCache(), CssParser::CacheStatus::Complete);
  EXPECT_EQ(readCache(), old);
  EXPECT_FALSE(fs::exists(receiptFile()));
  EXPECT_FALSE(fs::exists(stageFile()));
}

TEST_F(CssParserTest, FailedReadySyncCanRecoverOnlyTheAlreadySyncedStage) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto old = readCache();
  parser.clear();
  ASSERT_EQ(loadCss(parser, ".replacement { font-style: italic; }"), CssParser::ParseResult::Complete);
  HalFile::syncsBeforeFailure = 2;  // Receipt and stage sync; ready stamp fails.
  EXPECT_FALSE(parser.saveToCache(true));
  EXPECT_EQ(readCache(), old);
  CssParser restarted(cachePath());
  ASSERT_EQ(restarted.inspectCache(), CssParser::CacheStatus::Complete);
  ASSERT_EQ(restarted.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(restarted.resolveStyle("p", "replacement").fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, ShortOwnedPrefixIsPreservedRatherThanAdopted) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto old = readCache();
  parser.clear();
  ASSERT_EQ(loadCss(parser, ".replacement { font-style: italic; }"), CssParser::ParseResult::Complete);
  HalFile::writesBeforeShort = 3;  // Receipt header, path and checksum; then stage prefix.
  EXPECT_FALSE(parser.saveToCache(true));
  EXPECT_EQ(readCache(), old);
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Unavailable);
  EXPECT_TRUE(fs::exists(receiptFile()));
  EXPECT_TRUE(fs::exists(stageFile()));
}

TEST_F(CssParserTest, ShortReadyStampIsPreservedRatherThanPromoted) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto old = readCache();
  cssCacheTransaction::Generation generation{};
  generation.fill(0x71);
  ASSERT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  { std::ofstream out(receiptFile(), std::ios::binary | std::ios::app); out << "RD"; }
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Unavailable);
  EXPECT_EQ(readCache(), old);
  EXPECT_TRUE(fs::exists(receiptFile()));
}

TEST_F(CssParserTest, CheckedReceiptRecoversBothRenameBoundaries) {
  for (int boundary = 0; boundary < 2; ++boundary) {
    fs::remove_all(directory_);
    fs::create_directories(directory_);
    CssParser parser(cachePath());
    ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
    ASSERT_TRUE(parser.saveToCache(true));
    const auto old = readCache();
    parser.clear();
    ASSERT_EQ(loadCss(parser, ".replacement { font-style: italic; }"), CssParser::ParseResult::Complete);
    Storage.failNextRename(boundary ? stageFile().string() : cacheFile().string(),
                           boundary ? cacheFile().string() : previousFile().string());
    EXPECT_FALSE(parser.saveToCache(true)) << boundary;
    EXPECT_TRUE(fs::exists(receiptFile())) << boundary;
    EXPECT_TRUE(fs::exists(stageFile())) << boundary;
    if (boundary) {
      EXPECT_FALSE(fs::exists(cacheFile()));
      std::ifstream previous(previousFile(), std::ios::binary);
      EXPECT_EQ((std::vector<uint8_t>(std::istreambuf_iterator<char>(previous), {})), old);
    } else {
      EXPECT_EQ(readCache(), old);
    }
    CssParser restarted(cachePath());
    ASSERT_EQ(restarted.inspectCache(), CssParser::CacheStatus::Complete) << boundary;
    ASSERT_EQ(restarted.loadFromCache(), CssParser::CacheLoadResult::Complete);
    EXPECT_EQ(restarted.resolveStyle("p", "replacement").fontStyle, CssFontStyle::Italic);
    EXPECT_FALSE(fs::exists(receiptFile()));
    EXPECT_FALSE(fs::exists(stageFile()));
    EXPECT_FALSE(fs::exists(previousFile()));
  }
}

TEST_F(CssParserTest, CheckedReceiptRetiresOwnedIncompleteStageButPreservesForeignFiles) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto old = readCache();
  cssCacheTransaction::Generation generation{};
  generation.fill(0x42);
  ASSERT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  {
    std::ofstream out(stageFile(), std::ios::binary);
    const uint8_t prefix[] = {23, 0, 0, 0};
    out.write(reinterpret_cast<const char*>(prefix), sizeof(prefix));
    out.write(reinterpret_cast<const char*>(generation.data()), generation.size());
  }
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Complete);
  EXPECT_EQ(readCache(), old);
  EXPECT_FALSE(fs::exists(stageFile()));
  EXPECT_FALSE(fs::exists(receiptFile()));

  ASSERT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  { std::ofstream out(stageFile(), std::ios::binary); out << "foreign data"; }
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Unavailable);
  EXPECT_EQ(readCache(), old);
  EXPECT_TRUE(fs::exists(stageFile()));
  EXPECT_TRUE(fs::exists(receiptFile()));
}

TEST_F(CssParserTest, CheckedReceiptRecoversInterruptedCleanup) {
  for (int boundary = 0; boundary < 2; ++boundary) {
    fs::remove_all(directory_);
    fs::create_directories(directory_);
    CssParser parser(cachePath());
    ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
    ASSERT_TRUE(parser.saveToCache(true));
    parser.clear();
    ASSERT_EQ(loadCss(parser, ".replacement { font-style: italic; }"), CssParser::ParseResult::Complete);
    Storage.failNextRemove((boundary ? receiptFile() : previousFile()).string());
    EXPECT_FALSE(parser.saveToCache(true)) << boundary;
    EXPECT_TRUE(fs::exists(receiptFile()));
    CssParser restarted(cachePath());
    EXPECT_EQ(restarted.inspectCache(), CssParser::CacheStatus::Complete) << boundary;
    ASSERT_EQ(restarted.loadFromCache(), CssParser::CacheLoadResult::Complete);
    EXPECT_EQ(restarted.resolveStyle("p", "replacement").fontStyle, CssFontStyle::Italic);
    EXPECT_FALSE(fs::exists(receiptFile()));
    EXPECT_FALSE(fs::exists(previousFile()));
  }
}

TEST_F(CssParserTest, ReceiptBeforeStageIsRetriedWithoutChangingOldCache) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto old = readCache();
  cssCacheTransaction::Generation generation{};
  generation.fill(0x33);
  ASSERT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Complete);
  EXPECT_EQ(readCache(), old);
  EXPECT_FALSE(fs::exists(receiptFile()));
}

TEST_F(CssParserTest, PendingCssAliasedToLegacySectionCannotBeRemoved) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto old = readCache();
  cssCacheTransaction::Generation generation{};
  generation.fill(0x66);
  ASSERT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  fs::create_directories(directory_ / "sections");
  const auto section = directory_ / "sections/0.bin";
  {
    std::ofstream out(section, std::ios::binary);
    const uint8_t prefix[] = {23, 0, 0, 0};
    out.write(reinterpret_cast<const char*>(prefix), sizeof(prefix));
    out.write(reinterpret_cast<const char*>(generation.data()), generation.size());
  }
  fs::create_hard_link(section, stageFile());
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Unavailable);
  EXPECT_EQ(readCache(), old);
  EXPECT_TRUE(fs::exists(section));
  EXPECT_TRUE(fs::exists(stageFile()));
  EXPECT_TRUE(fs::exists(receiptFile()));
}

TEST_F(CssParserTest, PreviousCssAliasedToLegacySectionIsNeverDeleted) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto original = readCache();
  fs::create_directories(directory_ / "sections");
  const auto section = directory_ / "sections/0.bin";
  fs::create_hard_link(cacheFile(), section);
  parser.clear();
  ASSERT_EQ(loadCss(parser, ".replacement { font-style: italic; }"), CssParser::ParseResult::Complete);
  EXPECT_FALSE(parser.saveToCache(true));
  EXPECT_FALSE(fs::exists(previousFile()));
  EXPECT_TRUE(fs::exists(receiptFile()));
  std::ifstream in(section, std::ios::binary);
  EXPECT_EQ((std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {})), original);
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Complete);
  EXPECT_EQ(readCache(), original);
  EXPECT_FALSE(fs::exists(receiptFile()));
}

TEST_F(CssParserTest, PreviousCssAliasedToLegacyProgressBackupIsNeverDeleted) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto original = readCache();
  const auto progress = directory_ / "progress.legacy.123456";
  fs::create_hard_link(cacheFile(), progress);
  parser.clear();
  ASSERT_EQ(loadCss(parser, ".replacement { font-style: italic; }"), CssParser::ParseResult::Complete);
  EXPECT_FALSE(parser.saveToCache(true));
  std::ifstream in(progress, std::ios::binary);
  EXPECT_EQ((std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {})), original);
  EXPECT_FALSE(fs::exists(previousFile()));
  EXPECT_TRUE(fs::exists(receiptFile()));
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Complete);
  EXPECT_EQ(readCache(), original);
  EXPECT_FALSE(fs::exists(receiptFile()));
}

TEST_F(CssParserTest, ZeroLengthFileWithAllocatedAliasedClusterIsPreserved) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto original = readCache();
  cssCacheTransaction::Generation generation{};
  generation.fill(0x44);
  ASSERT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  HalFile receipt = Storage.open(receiptFile().c_str(), O_RDONLY);
  ASSERT_TRUE(receipt);
  const auto cluster = receipt.firstCluster();
  ASSERT_TRUE(receipt.close());
  { std::ofstream out(directory_ / "legacy-empty.user", std::ios::binary); }
  HalFile::fakeEmptyCluster = cluster;
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Unavailable);
  EXPECT_EQ(readCache(), original);
  EXPECT_TRUE(fs::exists(receiptFile()));
  EXPECT_TRUE(fs::exists(directory_ / "legacy-empty.user"));
}

TEST_F(CssParserTest, ReservedClusterMetadataCannotProveIndependence) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto original = readCache();
  cssCacheTransaction::Generation generation{};
  generation.fill(0x44);
  ASSERT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  { std::ofstream out(directory_ / "legacy-empty.user", std::ios::binary); }
  HalFile::fakeEmptyCluster = 1;
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Unavailable);
  EXPECT_EQ(readCache(), original);
  EXPECT_TRUE(fs::exists(receiptFile()));
  EXPECT_TRUE(fs::exists(directory_ / "legacy-empty.user"));
}

TEST_F(CssParserTest, ReceiptAliasedToUserFileIsNeverAppended) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  auto stage = readCache();
  cssCacheTransaction::Generation generation{};
  generation.fill(0x54);
  ASSERT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  std::copy(generation.begin(), generation.end(), stage.begin() + 4);
  uint32_t crc = esp_rom_crc32_le(0, stage.data(), kCachePrefixBytes);
  crc = esp_rom_crc32_le(crc, stage.data() + kCacheHeaderBytes, stage.size() - kCacheHeaderBytes);
  memcpy(stage.data() + kCachePrefixBytes, &crc, sizeof(crc));
  { std::ofstream out(stageFile(), std::ios::binary); out.write(reinterpret_cast<const char*>(stage.data()), stage.size()); }
  const auto userFile = directory_ / "legacy.user";
  fs::create_hard_link(receiptFile(), userFile);
  std::ifstream beforeFile(userFile, std::ios::binary);
  const std::vector<uint8_t> before{std::istreambuf_iterator<char>(beforeFile), {}};
  EXPECT_FALSE(cssCacheTransaction::markReady(cachePath(), generation));
  std::ifstream afterFile(userFile, std::ios::binary);
  EXPECT_EQ((std::vector<uint8_t>(std::istreambuf_iterator<char>(afterFile), {})), before);
}

TEST_F(CssParserTest, LargeDirectoryPreflightSupportsFormerCapAndRejectsOversizeBeforeReceipt) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto original = readCache();
  cssCacheTransaction::Generation generation{};
  generation.fill(0x37);
  Storage.syntheticEntries = 20000;  // More than the former 16,384 limit.
  EXPECT_TRUE(cssCacheTransaction::begin(cachePath(), generation));
  Storage.syntheticEntries = 0;
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Complete);
  EXPECT_EQ(readCache(), original);
  Storage.syntheticEntries = cssCacheTransaction::MAX_SCAN_ENTRIES;
  EXPECT_FALSE(cssCacheTransaction::begin(cachePath(), generation));
  EXPECT_FALSE(fs::exists(receiptFile()));
  EXPECT_EQ(readCache(), original);
  Storage.syntheticEntries = 0;
}

TEST_F(CssParserTest, UnknownCacheDirectoryIsPreservedDuringCssRebuild) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  fs::create_directories(directory_ / "future-font-cache");
  fs::create_directories(directory_ / "sections/future-layout");
  { std::ofstream out(directory_ / "sections/future-layout/user-data"); out << "nested"; }
  const auto artifact = directory_ / "future-font-cache/user-data";
  { std::ofstream out(artifact); out << "untouched"; }
  ASSERT_TRUE(parser.saveToCache(true));
  std::ifstream in(artifact);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), "untouched");
  std::ifstream nested(directory_ / "sections/future-layout/user-data");
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(nested), {}), "nested");
}

TEST_F(CssParserTest, OversizedDirectoryScanFailsWithoutChangingCache) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto original = readCache();
  Storage.syntheticEntries = cssCacheTransaction::MAX_SCAN_ENTRIES + 1;
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Unavailable);
  EXPECT_EQ(readCache(), original);
  Storage.syntheticEntries = 0;
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Complete);
}

TEST_F(CssParserTest, TornOrForeignReceiptNeverChangesExistingCache) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".original { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto old = readCache();
  { std::ofstream out(receiptFile(), std::ios::binary); out << "unknown receipt"; }
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Unavailable);
  EXPECT_FALSE(parser.saveToCache(true));
  EXPECT_EQ(readCache(), old);
  std::ifstream receipt(receiptFile(), std::ios::binary);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(receipt), {}), "unknown receipt");
}

TEST_F(CssParserTest, PendingGenerationCannotBeHydratedAndCanBeReplacedAfterRestart) {
  CssParser writer(cachePath());
  ASSERT_TRUE(writer.saveToCache(false, true));
  CssParser restarted(cachePath());
  ASSERT_EQ(restarted.inspectCache(), CssParser::CacheStatus::Pending);
  EXPECT_EQ(restarted.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  ASSERT_EQ(loadCss(restarted, ".replacement { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(restarted.saveToCache(false));
  EXPECT_EQ(restarted.inspectCache(), CssParser::CacheStatus::Partial);
  EXPECT_EQ(restarted.loadFromCache(), CssParser::CacheLoadResult::Complete);
}

TEST_F(CssParserTest, GenerationIsFreshAndChecksumRejectsCorruptPayload) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".original { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser::CacheGeneration first{}, second{};
  ASSERT_TRUE(writer.readCacheGeneration(first));
  ASSERT_TRUE(writer.saveToCache(true));
  ASSERT_TRUE(writer.readCacheGeneration(second));
  EXPECT_NE(first, second);
  auto corrupt = readCache();
  ASSERT_GT(corrupt.size(), kCacheHeaderBytes);
  corrupt.back() ^= 1;
  writeCache(corrupt, false);
  EXPECT_FALSE(writer.readCacheGeneration(second));
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Invalid);
  EXPECT_EQ(writer.loadFromCache(), CssParser::CacheLoadResult::Invalid);
}

TEST_F(CssParserTest, ZeroAndDamagedGenerationAreRejected) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  auto cache = readCache();
  std::fill(cache.begin() + 4, cache.begin() + kCachePrefixBytes, 0);
  writeCache(cache);  // Recompute CRC: the reserved zero token is still invalid.
  CssParser::CacheGeneration generation{};
  EXPECT_FALSE(writer.readCacheGeneration(generation));
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Invalid);
  cache = readCache();
  cache[5] = 1;
  writeCache(cache, false);  // Corrupt a generation byte without updating CRC.
  EXPECT_FALSE(writer.readCacheGeneration(generation));
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Invalid);
}

TEST_F(CssParserTest, ReadFailureDoesNotTreatThePublishedCacheAsInvalid) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".original { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  const auto original = readCache();
  HalFile::failNextRead = true;
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Unavailable);
  HalFile::failNextRead = true;
  EXPECT_EQ(writer.loadFromCache(), CssParser::CacheLoadResult::Unavailable);
  EXPECT_EQ(readCache(), original);
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Complete);
}

TEST_F(CssParserTest, UnknownLegacyTemporaryOrBackupIsIgnoredAndPreserved) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".original { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  for (const auto& obstruction : {cacheTempFile(), cacheBackupFile()}) {
    { std::ofstream out(obstruction, std::ios::binary); out << "unknown recovery data"; }
    EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Complete);
    EXPECT_TRUE(writer.saveToCache(true));
    std::ifstream in(obstruction, std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), "unknown recovery data");
    fs::remove(obstruction);
  }
}

TEST_F(CssParserTest, LegacyBackupAliasedToCurrentCachePreventsCleanup) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".original { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  const auto original = readCache();
  fs::create_hard_link(cacheFile(), cacheBackupFile());
  EXPECT_FALSE(writer.saveToCache(true));
  std::ifstream in(cacheBackupFile(), std::ios::binary);
  EXPECT_EQ((std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {})), original);
  EXPECT_FALSE(fs::exists(previousFile()));
  EXPECT_TRUE(fs::exists(receiptFile()));
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Complete);
  EXPECT_EQ(readCache(), original);
}

TEST_F(CssParserTest, FailedSyncKeepsThePublishedCssCache) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".original { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  const auto original = readCache();
  CssParser::CacheGeneration originalGeneration{}, restoredGeneration{};
  ASSERT_TRUE(writer.readCacheGeneration(originalGeneration));
  ASSERT_EQ(loadCss(writer, ".replacement { font-style: italic; }\n"), CssParser::ParseResult::Complete);

  HalFile::failNextSync = true;
  EXPECT_FALSE(writer.saveToCache(true));
  EXPECT_EQ(readCache(), original);
  ASSERT_TRUE(writer.readCacheGeneration(restoredGeneration));
  EXPECT_EQ(restoredGeneration, originalGeneration);
  EXPECT_FALSE(fs::exists(cacheTempFile()));
  EXPECT_FALSE(fs::exists(cacheBackupFile()));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(reader.resolveStyle("span", "original").fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(reader.resolveStyle("span", "replacement").hasFontStyle());
}

TEST_F(CssParserTest, UnknownBackupWithoutFinalIsNeverAdopted) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".original { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  const auto original = readCache();
  fs::rename(cacheFile(), cacheBackupFile());
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Missing);
  EXPECT_EQ(writer.loadFromCache(), CssParser::CacheLoadResult::Unavailable);
  EXPECT_TRUE(writer.saveToCache(true));
  EXPECT_TRUE(fs::exists(cacheFile()));
  std::ifstream in(cacheBackupFile(), std::ios::binary);
  EXPECT_EQ((std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {})), original);
}

TEST_F(CssParserTest, CacheHydrationRejectsInvalidStyleEnumBytes) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { font-weight: bold; margin-top: 2em; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  const std::vector<uint8_t> validCache = readCache();
  ASSERT_GE(validCache.size(), kCacheHeaderBytes + sizeof(uint16_t));
  const size_t styleOffset = kCacheHeaderBytes + sizeof(uint16_t);

  std::vector<size_t> enumOffsets = {0, 1, 2, 3, 4};
  for (size_t i = 0; i < kStyleLengthFieldCount; ++i) {
    enumOffsets.push_back(kStyleEnumPrefixBytes + i * kStyleLengthBytes + sizeof(decltype(CssLength::value)));
  }
  enumOffsets.push_back(kStyleEnumPrefixBytes + kStyleLengthFieldCount * kStyleLengthBytes);
  enumOffsets.push_back(kStyleEnumPrefixBytes + kStyleLengthFieldCount * kStyleLengthBytes + 1);

  for (const size_t enumOffset : enumOffsets) {
    SCOPED_TRACE(enumOffset);
    std::vector<uint8_t> corruptedCache = validCache;
    ASSERT_LT(styleOffset + enumOffset, corruptedCache.size());
    corruptedCache[styleOffset + enumOffset] = 0xff;
    writeCache(corruptedCache);

    CssParser reader(cachePath());
    EXPECT_EQ(reader.inspectCache(), CssParser::CacheStatus::Invalid);
    EXPECT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Invalid);
    EXPECT_TRUE(reader.empty());
  }
}

TEST_F(CssParserTest, ParsesFontSizeUnitsAndKeywords) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    ".em { font-size: 1.5em; }\n"
                    ".pct { font-size: 80%; }\n"
                    ".px { font-size: 24px; }\n"
                    ".pt { font-size: 18pt; }\n"
                    ".kw { font-size: x-large; }\n"
                    ".rel { font-size: smaller; }\n"
                    ".bad { font-size: 2vw; }\n"),
            CssParser::ParseResult::Complete);

  const auto size = [&](const char* cls) { return parser.resolveStyle("p", cls).fontSize; };
  EXPECT_FLOAT_EQ(size("em").value, 1.5f);
  EXPECT_EQ(size("em").unit, CssUnit::Em);
  EXPECT_FLOAT_EQ(size("pct").value, 0.8f);
  EXPECT_EQ(size("pct").unit, CssUnit::Em);
  EXPECT_FLOAT_EQ(size("px").value, 1.5f);
  EXPECT_EQ(size("px").unit, CssUnit::Rem);
  EXPECT_FLOAT_EQ(size("pt").value, 1.5f);
  EXPECT_FLOAT_EQ(size("kw").value, 1.5f);
  EXPECT_EQ(size("kw").unit, CssUnit::Rem);
  EXPECT_FLOAT_EQ(size("rel").value, 0.83f);
  EXPECT_FALSE(parser.resolveStyle("p", "bad").hasFontSize());
}

TEST_F(CssParserTest, MatchesIdAndCompoundClassSelectors) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    "#title { text-align: center; }\n"
                    "h1#title { font-weight: bold; }\n"
                    ".first.noindent { text-indent: 0; }\n"
                    "p.b.a { font-style: italic; }\n"
                    "*.star { text-align: right; }\n"),
            CssParser::ParseResult::Complete);

  const CssStyle title = parser.resolveStyle("h1", "", "Title");
  EXPECT_EQ(title.textAlign, CssTextAlign::Center);
  EXPECT_EQ(title.fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(parser.resolveStyle("h2", "", "title").hasFontWeight());

  EXPECT_TRUE(parser.resolveStyle("p", "noindent other first").hasTextIndent());
  EXPECT_FALSE(parser.resolveStyle("p", "first").hasTextIndent());
  EXPECT_EQ(parser.resolveStyle("p", "a b").fontStyle, CssFontStyle::Italic);
  EXPECT_FALSE(parser.resolveStyle("div", "a b").hasFontStyle());
  EXPECT_EQ(parser.resolveStyle("div", "star").textAlign, CssTextAlign::Right);
}

TEST_F(CssParserTest, MatchesDescendantAndChildSelectorsAgainstAncestors) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    "p { text-align: justify; }\n"
                    ".poem p { text-align: left; }\n"
                    "blockquote > p { font-style: italic; }\n"
                    "p + p { font-weight: bold; }\n"
                    "a:hover { font-weight: bold; }\n"),
            CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 3u);

  const CssAncestor body = CssParser::makeAncestor("body", "", "");
  const CssAncestor poem = CssParser::makeAncestor("div", "Poem stanza", "");
  const CssAncestor quote = CssParser::makeAncestor("blockquote", "", "");

  const CssAncestor inPoem[] = {body, poem, CssParser::makeAncestor("div", "", "")};
  EXPECT_EQ(parser.resolveStyle("p", "", "", inPoem, 3).textAlign, CssTextAlign::Left);

  const CssAncestor plain[] = {body};
  EXPECT_EQ(parser.resolveStyle("p", "", "", plain, 1).textAlign, CssTextAlign::Justify);
  EXPECT_EQ(parser.resolveStyle("p", "").textAlign, CssTextAlign::Justify);

  const CssAncestor directQuote[] = {body, quote};
  EXPECT_EQ(parser.resolveStyle("p", "", "", directQuote, 2).fontStyle, CssFontStyle::Italic);
  const CssAncestor nestedQuote[] = {body, quote, poem};
  EXPECT_FALSE(parser.resolveStyle("p", "", "", nestedQuote, 3).hasFontStyle());
  EXPECT_FALSE(parser.resolveStyle("p", "", "", nestedQuote, 3).hasFontWeight());
}

TEST_F(CssParserTest, AppliesRulesInSpecificityOrder) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    "#x { text-align: right; }\n"
                    ".c { text-align: center; }\n"
                    "div p { text-align: left; }\n"
                    "p { text-align: justify; }\n"),
            CssParser::ParseResult::Complete);
  const CssAncestor ancestors[] = {CssParser::makeAncestor("div", "", "")};
  EXPECT_EQ(parser.resolveStyle("p", "", "", ancestors, 1).textAlign, CssTextAlign::Left);
  EXPECT_EQ(parser.resolveStyle("p", "c", "", ancestors, 1).textAlign, CssTextAlign::Center);
  EXPECT_EQ(parser.resolveStyle("p", "c", "x", ancestors, 1).textAlign, CssTextAlign::Right);
}

TEST_F(CssParserTest, EqualSpecificityUsesSourceOrderAcrossStylesheetsAndCache) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".z { font-weight: bold; } .a { font-weight: normal; }"), CssParser::ParseResult::Complete);
  for (const char* classes : {"z a", "a z"}) {
    EXPECT_EQ(writer.resolveStyle("p", classes).fontWeight, CssFontWeight::Normal);
  }
  // A later rule for .z must not move its earlier font-weight declaration past .a.
  ASSERT_EQ(loadCss(writer, ".z { font-style: italic; } div p { text-align: right; } body p { text-align: left; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const CssAncestor ancestors[] = {CssParser::makeAncestor("body", "", ""), CssParser::makeAncestor("div", "", "")};
  for (const CssParser* parser : {&writer, &reader}) {
    for (const char* classes : {"z a", "a z"}) {
      const auto style = parser->resolveStyle("p", classes, "", ancestors, 2);
      EXPECT_EQ(style.fontWeight, CssFontWeight::Normal);
      EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
      EXPECT_EQ(style.textAlign, CssTextAlign::Left);
    }
  }
  ASSERT_EQ(loadCss(reader, ".z { font-weight: bold; }"), CssParser::ParseResult::Complete);
  for (const char* classes : {"z a", "a z"}) {
    EXPECT_EQ(reader.resolveStyle("p", classes).fontWeight, CssFontWeight::Bold);
  }
}

TEST_F(CssParserTest, RepeatedRulesBeyondOneMatchBatchKeepEarlierProperties) {
  CssParser writer(cachePath());
  std::string css = ".z { font-style: italic; }";
  for (int i = 0; i < 20; ++i) {
    css += ".z { font-weight: bold; } .a { font-weight: normal; }";
  }
  ASSERT_EQ(loadCss(writer, css), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  for (const CssParser* parser : {&writer, &reader}) {
    for (const char* classes : {"z a", "a z"}) {
      const auto style = parser->resolveStyle("p", classes);
      EXPECT_EQ(style.fontWeight, CssFontWeight::Normal);
      EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
    }
  }
}

TEST_F(CssParserTest, CacheRoundTripsContextualAndFontSizeRules) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".poem p { font-size: 0.9em; }\n#t.a.b { font-weight: bold; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const CssAncestor ancestors[] = {CssParser::makeAncestor("div", "poem", "")};
  const CssStyle style = reader.resolveStyle("p", "", "", ancestors, 1);
  EXPECT_TRUE(style.hasFontSize());
  EXPECT_FLOAT_EQ(style.fontSize.value, 0.9f);
  EXPECT_EQ(reader.resolveStyle("span", "b a", "t").fontWeight, CssFontWeight::Bold);
}

TEST_F(CssParserTest, ParsesSmallCapsAndForcedPageBreaks) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    ".sc { font-variant: small-caps; }\n"
                    ".asc { font-variant-caps: all-small-caps; }\n"
                    ".normal { font-variant: normal; }\n"
                    ".before { page-break-before: always; }\n"
                    ".after { break-after: right; }\n"
                    ".avoid { page-break-before: avoid; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_TRUE(reader.resolveStyle("span", "sc").smallCaps);
  EXPECT_TRUE(reader.resolveStyle("span", "asc").smallCaps);
  const CssStyle normal = reader.resolveStyle("span", "normal");
  EXPECT_TRUE(normal.hasSmallCaps());
  EXPECT_FALSE(normal.smallCaps);
  EXPECT_TRUE(reader.resolveStyle("div", "before").pageBreakBefore);
  EXPECT_TRUE(reader.resolveStyle("div", "after").pageBreakAfter);
  const CssStyle avoid = reader.resolveStyle("div", "avoid");
  EXPECT_TRUE(avoid.hasPageBreakBefore());
  EXPECT_FALSE(avoid.pageBreakBefore);
}

TEST_F(CssParserTest, ParsesBordersAndBackgroundShade) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    ".all { border: 1px solid #000; }\n"
                    ".top { border-top: thick double; }\n"
                    ".edges { border-width: 2px 0; border-style: solid; }\n"
                    ".nostyle { border-bottom: 1px; }\n"
                    ".long { border-left-width: 3pt; border-left-style: dashed; }\n"
                    ".gray { background-color: #eee; }\n"
                    ".white { background-color: #fff; }\n"
                    ".dark { background: black; }\n"
                    ".rgb { background: rgb(200, 200, 200) url(x.png) no-repeat; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const CssStyle all = reader.resolveStyle("div", "all");
  EXPECT_TRUE(all.borderTop.visible() && all.borderRight.visible() && all.borderBottom.visible() &&
              all.borderLeft.visible());
  EXPECT_EQ(all.borderLeft.width, 1);
  EXPECT_EQ(all.borderLeft.style, CssBorderStyle::Solid);

  const CssStyle top = reader.resolveStyle("div", "top");
  EXPECT_EQ(top.borderTop.width, 3);
  EXPECT_EQ(top.borderTop.style, CssBorderStyle::Double);
  EXPECT_FALSE(top.borderBottom.visible());

  const CssStyle edges = reader.resolveStyle("div", "edges");
  EXPECT_TRUE(edges.borderTop.visible());
  EXPECT_TRUE(edges.borderBottom.visible());
  EXPECT_FALSE(edges.borderLeft.visible());

  EXPECT_FALSE(reader.resolveStyle("div", "nostyle").hasVisibleBorder());
  const CssStyle dashed = reader.resolveStyle("div", "long");
  EXPECT_EQ(dashed.borderLeft.width, 4);
  EXPECT_EQ(dashed.borderLeft.style, CssBorderStyle::Dashed);

  EXPECT_TRUE(reader.resolveStyle("div", "gray").shaded);
  EXPECT_FALSE(reader.resolveStyle("div", "white").shaded);
  EXPECT_FALSE(reader.resolveStyle("div", "dark").shaded);
  EXPECT_TRUE(reader.resolveStyle("div", "rgb").shaded);
}

TEST_F(CssParserTest, StoresFirstLetterRulesSeparately) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "p::first-letter { font-size: 3em; float: left; }\n"
                    ".chapter p:first-letter { initial-letter: 4 3; }\n"
                    "p { text-indent: 1em; }\n"
                    "p::before { content: 'x'; font-weight: bold; }\n"),
            CssParser::ParseResult::Complete);
  EXPECT_TRUE(writer.hasFirstLetterRules());
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_TRUE(reader.hasFirstLetterRules());
  const CssStyle paragraph = reader.resolveStyle("p", "");
  EXPECT_TRUE(paragraph.hasTextIndent());
  EXPECT_FALSE(paragraph.hasFontSize());
  EXPECT_FALSE(paragraph.hasFontWeight());

  const CssStyle letter = reader.resolveStyle("p", "", "", nullptr, 0, true);
  EXPECT_TRUE(letter.floatLeft);
  EXPECT_FLOAT_EQ(letter.fontSize.value, 3.0f);
  EXPECT_FALSE(letter.hasTextIndent());
  EXPECT_EQ(letter.initialLetter, 0);

  const CssAncestor chapter[] = {CssParser::makeAncestor("div", "chapter", "")};
  EXPECT_EQ(reader.resolveStyle("p", "", "", chapter, 1, true).initialLetter, 4);
}

TEST_F(CssParserTest, CacheHydrationRejectsNonFiniteStyleLengths) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { margin-top: 2em; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  const std::vector<uint8_t> validCache = readCache();
  ASSERT_GE(validCache.size(), kCacheHeaderBytes + sizeof(uint16_t));
  const size_t firstLengthOffset = kCacheHeaderBytes + sizeof(uint16_t) + kStyleEnumPrefixBytes;

  using LengthValue = decltype(CssLength::value);
  for (const LengthValue invalidValue :
       {std::numeric_limits<LengthValue>::quiet_NaN(), std::numeric_limits<LengthValue>::infinity(),
        -std::numeric_limits<LengthValue>::infinity()}) {
    std::vector<uint8_t> corruptedCache = validCache;
    ASSERT_LE(firstLengthOffset + sizeof(invalidValue), corruptedCache.size());
    memcpy(corruptedCache.data() + firstLengthOffset, &invalidValue, sizeof(invalidValue));
    writeCache(corruptedCache);

    CssParser reader(cachePath());
    EXPECT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Invalid);
    EXPECT_TRUE(reader.empty());
  }
}

}  // namespace

TEST_F(CssParserTest, PreservedWhitespaceSurvivesCacheAndNormalOverridesIt) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".mono { white-space: pre-wrap; } .normal { white-space: normal; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  auto style = reader.resolveStyle("p", "mono");
  ASSERT_TRUE(style.defined.whiteSpace);
  EXPECT_TRUE(style.preserveWhitespace);
  style.applyOver(reader.resolveStyle("span", "normal"));
  EXPECT_FALSE(style.preserveWhitespace);
}

TEST_F(CssParserTest, WhiteSpacePreservationValuesAndUnsupportedOverrides) {
  for (const char* value : {"pre", "pre-wrap", "break-spaces", "PRE", "BREAK-SPACES !important"}) {
    const std::string declaration = std::string("white-space: ") + value;
    auto style = CssParser::parseInlineStyle(declaration);
    EXPECT_TRUE(style.defined.whiteSpace) << value;
    EXPECT_TRUE(style.preserveWhitespace) << value;
    style.applyOver(CssParser::parseInlineStyle("white-space: normal"));
    EXPECT_TRUE(style.defined.whiteSpace);
    EXPECT_FALSE(style.preserveWhitespace);
  }
  const auto unsupported = CssParser::parseInlineStyle("white-space: nowrap");
  EXPECT_FALSE(unsupported.defined.whiteSpace);
  auto style = CssParser::parseInlineStyle("white-space: pre; white-space: nowrap");
  EXPECT_TRUE(style.defined.whiteSpace);
  EXPECT_TRUE(style.preserveWhitespace);
  style.applyOver(unsupported);
  EXPECT_TRUE(style.preserveWhitespace);
}

TEST_F(CssParserTest, BorderComponentsCascadeIndependentlyAndSurviveCache) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "p { border: 1px solid; } .wide { border-width: 2px; } "
                    "div { border-width: 3px; } .solid { border-style: solid; } "
                    ".top { border-top-width: 4px; border-left-style: dashed; } "
                    ".none { border-style: none; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  for (const CssParser* parser : {&writer, &reader}) {
    const auto wide = parser->resolveStyle("p", "wide");
    EXPECT_TRUE(wide.hasVisibleBorder());
    EXPECT_EQ(wide.borderTop.width, 2);
    EXPECT_EQ(wide.borderTop.style, CssBorderStyle::Solid);
    const auto solid = parser->resolveStyle("div", "solid");
    EXPECT_TRUE(solid.hasVisibleBorder());
    EXPECT_EQ(solid.borderLeft.width, 3);
    const auto top = parser->resolveStyle("p", "top");
    EXPECT_EQ(top.borderTop.width, 4);
    EXPECT_EQ(top.borderTop.style, CssBorderStyle::Solid);
    EXPECT_EQ(top.borderLeft.width, 1);
    EXPECT_EQ(top.borderLeft.style, CssBorderStyle::Dashed);
    EXPECT_FALSE(parser->resolveStyle("p", "none").hasVisibleBorder());
  }
  const auto inlineStyle = CssParser::parseInlineStyle("border-style: solid; border-width: 2px");
  EXPECT_TRUE(inlineStyle.hasVisibleBorder());
  EXPECT_EQ(inlineStyle.borderTop.width, 2);
}

TEST_F(CssParserTest, DescendantRetriesWholeChildChain) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, "body > div p { font-weight: bold; } body > div > p { font-style: italic; }"),
            CssParser::ParseResult::Complete);
  const CssAncestor ancestors[] = {CssParser::makeAncestor("body", "", ""), CssParser::makeAncestor("div", "", ""),
                                   CssParser::makeAncestor("div", "", "")};
  const auto style = parser.resolveStyle("p", "", "", ancestors, 3);
  EXPECT_EQ(style.fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(style.hasFontStyle());
}

TEST_F(CssParserTest, CompactCacheInspectionRejectsInvalidReferencesAndAdjacentRules) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { font-weight: bold; } .b { font-style: italic; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  const auto original = readCache();
  uint16_t styleCount = 0;
  memcpy(&styleCount, original.data() + kCacheHeaderBytes, sizeof(styleCount));
  constexpr size_t styleBytes = 5 + kStyleLengthFieldCount * kStyleLengthBytes + 6 + 13 + sizeof(uint32_t);
  const size_t firstRule = kCacheHeaderBytes + sizeof(styleCount) + styleCount * styleBytes;
  uint16_t length = 0;
  memcpy(&length, original.data() + firstRule, sizeof(length));
  ASSERT_EQ(length, 2u);
  const size_t firstIndex = firstRule + sizeof(length);
  const size_t secondRule = firstRule + 2 * sizeof(uint16_t) + length;
  ASSERT_LT(secondRule + sizeof(length) + length, original.size());

  auto invalidIndex = original;
  memcpy(invalidIndex.data() + firstIndex, &styleCount, sizeof(styleCount));
  writeCache(invalidIndex);
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Invalid);
  EXPECT_EQ(writer.loadFromCache(), CssParser::CacheLoadResult::Invalid);

  auto duplicate = original;
  memcpy(duplicate.data() + secondRule + 2 * sizeof(uint16_t), original.data() + firstRule + 2 * sizeof(uint16_t),
         length);
  writeCache(duplicate);
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Invalid);
  EXPECT_EQ(writer.loadFromCache(), CssParser::CacheLoadResult::Invalid);
}

TEST_F(CssParserTest, UpgradesCompactVersion20WithoutChangingRules) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".original { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  auto compact = readCache();
  ASSERT_GT(compact.size(), kCacheHeaderBytes);
  compact[0] = 20;
  compact.erase(compact.begin() + 4, compact.begin() + kCacheHeaderBytes);
  writeCache(compact);
  CssParser reader(cachePath());
  EXPECT_EQ(reader.inspectCache(), CssParser::CacheStatus::LegacyComplete);
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(reader.resolveStyle("span", "original").fontWeight, CssFontWeight::Bold);
  ASSERT_TRUE(reader.saveToCache(true));
  CssParser::CacheGeneration generation{};
  EXPECT_TRUE(reader.readCacheGeneration(generation));
  EXPECT_EQ(reader.inspectCache(), CssParser::CacheStatus::Complete);
}

TEST_F(CssParserTest, UpgradesPreviousCacheWithoutChangingRules) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".z { font-style: italic; } .a { font-weight: bold; } .z { font-weight: normal; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  const auto compact = readCache();
  uint16_t ruleCount = 0, styleCount = 0;
  memcpy(&ruleCount, compact.data() + 2, sizeof(ruleCount));
  memcpy(&styleCount, compact.data() + kCacheHeaderBytes, sizeof(styleCount));
  constexpr size_t styleBytes = 5 + kStyleLengthFieldCount * kStyleLengthBytes + 6 + 13 + sizeof(uint32_t);
  std::vector<uint8_t> legacy = {19, compact[1], compact[2], compact[3]};
  size_t pos = kCacheHeaderBytes + sizeof(styleCount) + styleCount * styleBytes;
  for (uint16_t i = 0; i < ruleCount; ++i) {
    uint16_t length = 0, index = 0;
    memcpy(&length, compact.data() + pos, sizeof(length));
    memcpy(&index, compact.data() + pos + sizeof(length), sizeof(index));
    pos += 2 * sizeof(uint16_t);
    ASSERT_LT(index, styleCount);
    ASSERT_LE(pos + length, compact.size());
    legacy.insert(legacy.end(), reinterpret_cast<const uint8_t*>(&length),
                  reinterpret_cast<const uint8_t*>(&length) + sizeof(length));
    legacy.insert(legacy.end(), compact.begin() + pos, compact.begin() + pos + length);
    legacy.insert(legacy.end(), compact.begin() + kCacheHeaderBytes + sizeof(styleCount) + index * styleBytes,
                  compact.begin() + kCacheHeaderBytes + sizeof(styleCount) + (index + 1) * styleBytes);
    pos += length;
  }
  writeCache(legacy);
  CssParser reader(cachePath());
  EXPECT_EQ(reader.inspectCache(), CssParser::CacheStatus::LegacyComplete);
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const auto original = writer.resolveStyle("p", "a z");
  const auto upgraded = reader.resolveStyle("p", "a z");
  EXPECT_EQ(original.fontStyle, upgraded.fontStyle);
  EXPECT_EQ(original.fontWeight, upgraded.fontWeight);
  Storage.failNextRename(stageFile().string(), cacheFile().string());
  EXPECT_FALSE(reader.saveToCache(true));
  ASSERT_FALSE(fs::exists(cacheFile()));
  std::ifstream previous(previousFile(), std::ios::binary);
  EXPECT_EQ((std::vector<uint8_t>(std::istreambuf_iterator<char>(previous), {})), legacy);
  EXPECT_EQ(reader.inspectCache(), CssParser::CacheStatus::Complete);
  EXPECT_FALSE(fs::exists(stageFile()));
  EXPECT_FALSE(fs::exists(previousFile()));
  EXPECT_FALSE(fs::exists(receiptFile()));
}

TEST_F(CssParserTest, PublisherCollectionIsOptInAndPreservesPreviousCache) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".saved { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  CssParser::CacheGeneration generation{};
  ASSERT_TRUE(parser.getValidatedGeneration(generation));
  const auto saved = readCache();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: Hidden; src: url(font.ttf); }"),
            CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.publisherFonts(), nullptr);
  parser.clear();
  parser.enablePublisherFontCollection();
  EXPECT_FALSE(parser.getValidatedGeneration(generation));
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: Hidden; src: url(font.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(parser.publisherFonts()->faceCount(), 1);
  HalFile::writesBeforeFailure = 0;
  EXPECT_FALSE(parser.saveToCache(true));
  EXPECT_EQ(readCache(), saved);
}

TEST_F(CssParserTest, PublisherCollectionPreservesExactNamesStylesAndCssBaseDirectories) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  const std::string css =
      ".a { font-family: hzkvwrsji; } .b { font-family: vjpflhpsq; }"
      "@font-face { font-family: hzkvwrsji; src: url(font.ttf); }"
      "@font-face { font-family: vjpflhpsq; font-weight: bold; font-style: italic; "
      "src: url(font.ttf); }";
  struct Source {
    const std::string* css;
  } source{&css};
  const auto chunks = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& text = *static_cast<Source*>(raw)->css;
    for (size_t i = 0; i < text.size(); ++i)
      if (!consume(context, reinterpret_cast<const uint8_t*>(text.data() + i), 1)) return false;
    return true;
  };
  ASSERT_EQ(parser.loadFromChunks(chunks, &source, "OPS/a/"), CssParser::ParseResult::Complete);
  ASSERT_EQ(parser.loadFromChunks(chunks, &source, "OPS/b/"), CssParser::ParseResult::Complete);
  const auto* table = parser.publisherFonts();
  ASSERT_NE(table, nullptr);
  ASSERT_EQ(table->familyCount(), 2);
  ASSERT_EQ(table->faceCount(), 4);
  const auto a = parser.resolveStyle("p", "a");
  const auto b = parser.resolveStyle("p", "b");
  EXPECT_TRUE(a.hasFontFamily());
  EXPECT_TRUE(b.hasFontFamily());
  EXPECT_NE(a.fontFamily, b.fontFamily);
  EXPECT_EQ(table->findFamily("HZKVWRSJI"), a.fontFamily);
  EXPECT_EQ(table->findFamily("vjpflhpsq"), b.fontFamily);
  EXPECT_EQ(table->path(*table->face(0)), "OPS/a/font.ttf");
  EXPECT_EQ(table->path(*table->face(2)), "OPS/b/font.ttf");
  EXPECT_EQ(table->face(1)->style, 3);
}

TEST_F(CssParserTest, PublisherCollectionSkipsUnsupportedSourcesAndMarksOversizePartial) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: A; src: url(font.woff2), url(https://x/font.ttf); }"),
            CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.publisherFonts(), nullptr);
  const std::string oversized = "@font-face { font-family: A; src: url(" + std::string(1100, 'a') + "); }";
  EXPECT_EQ(loadCss(parser, oversized), CssParser::ParseResult::Partial);
  EXPECT_FALSE(parser.saveToCache(true));
}

TEST_F(CssParserTest, PublisherGenericFamiliesOverrideAnInheritedPublisherFamily) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, ".named { font-family: \"A, B\", serif; } .generic { font-family: serif; }"
                            "@font-face { font-family: \"A, B\"; src: url(font.ttf); }"),
            CssParser::ParseResult::Complete);
  const auto named = parser.resolveStyle("p", "named");
  const auto generic = parser.resolveStyle("p", "generic");
  ASSERT_TRUE(named.hasFontFamily());
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(parser.publisherFonts()->family(named.fontFamily), "A, B");
  EXPECT_TRUE(generic.hasFontFamily());
  EXPECT_EQ(generic.fontFamily, 0);
  auto inherited = named;
  inherited.applyOver(generic);
  EXPECT_EQ(inherited.fontFamily, 0);
}

TEST_F(CssParserTest, PublisherFaceUsesSupportedRelativeFallback) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: A; src: URL(font.woff2), URL(font.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 1);
  EXPECT_EQ(parser.publisherFonts()->path(*parser.publisherFonts()->face(0)), "font.ttf");
}

TEST_F(CssParserTest, PublisherPayloadRoundTripsWithTheSameCheckedGeneration) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    ".a { font-family: hzkvwrsji; } .b { font-family: vjpflhpsq; }"
                    "@font-face { font-family: hzkvwrsji; src: url(a.ttf); }"
                    "@font-face { font-family: vjpflhpsq; font-weight: bold; src: url(b.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  CssParser::CacheGeneration generation{};
  ASSERT_TRUE(parser.getValidatedGeneration(generation));
  const auto saved = readCache();
  ASSERT_GE(saved.size(), kCacheHeaderBytes + 2);
  EXPECT_EQ(saved[0], 23);
  EXPECT_NE(saved[1] & 4, 0);
  parser.clear();
  ASSERT_EQ(parser.inspectCache(), CssParser::CacheStatus::Complete);
  CssParser::CacheGeneration inspected{};
  ASSERT_TRUE(parser.getValidatedGeneration(inspected));
  EXPECT_EQ(generation, inspected);
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 2);
  const auto a = parser.resolveStyle("p", "a");
  const auto b = parser.resolveStyle("p", "b");
  EXPECT_NE(a.fontFamily, b.fontFamily);
  EXPECT_EQ(parser.publisherFonts()->findFamily("hzkvwrsji"), a.fontFamily);
  EXPECT_EQ(parser.publisherFonts()->findFamily("vjpflhpsq"), b.fontFamily);
  EXPECT_EQ(parser.publisherFonts()->path(*parser.publisherFonts()->face(1)), "b.ttf");
  EXPECT_EQ(parser.publisherFonts()->face(1)->style, 1);
}

TEST_F(CssParserTest, PreviousV23RequiresSourceRescanForPublisherCollection) {
  CssParser old(cachePath());
  ASSERT_EQ(loadCss(old, ".a { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(old.saveToCache(true));
  const auto saved = readCache();
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::NeedsPublisherSource);
  CssParser::CacheGeneration generation{};
  EXPECT_FALSE(parser.getValidatedGeneration(generation));
  EXPECT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  EXPECT_EQ(readCache(), saved);
}

TEST_F(CssParserTest, PreviousPartialV23AlsoRequiresPublisherSource) {
  CssParser old(cachePath());
  ASSERT_EQ(loadCss(old, ".a { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(old.saveToCache(false));
  const auto saved = readCache();
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::NeedsPublisherSource);
  CssParser::CacheGeneration generation{};
  EXPECT_FALSE(parser.getValidatedGeneration(generation));
  EXPECT_EQ(readCache(), saved);
}

TEST_F(CssParserTest, PublisherPayloadRejectsCorruptReferencesAfterChecksumRepair) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, ".a { font-family: A; } @font-face { font-family: A; src: url(font.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto original = readCache();
  auto damaged = original;
  ASSERT_GT(damaged.size(), kCacheHeaderBytes + 6);
  damaged[kCacheHeaderBytes] = 65;  // More than the maximum family count.
  writeCache(damaged);
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Invalid);
  EXPECT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  writeCache(original);

  damaged = original;
  size_t offset = kCacheHeaderBytes;
  ASSERT_EQ(damaged[offset++], 1);  // One family.
  ASSERT_EQ(damaged[offset++], 1);  // One face.
  ASSERT_EQ(damaged[offset++], 0);  // No fallback choices.
  offset += 1 + damaged[offset];  // Family length and bytes.
  damaged[offset] = 0;  // A face cannot reference family zero.
  writeCache(damaged);
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Invalid);
  EXPECT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Invalid);
}

TEST_F(CssParserTest, PublisherReceiptRecoveryNeverMixesOldRulesAndNewFaces) {
  for (int boundary = 0; boundary < 2; ++boundary) {
    fs::remove_all(directory_);
    fs::create_directories(directory_);
    CssParser parser(cachePath());
    parser.enablePublisherFontCollection();
    ASSERT_EQ(loadCss(parser, ".old { font-family: Old; } @font-face { font-family: Old; src: url(old.ttf); }"),
              CssParser::ParseResult::Complete);
    ASSERT_TRUE(parser.saveToCache(true));
    const auto old = readCache();
    CssParser::CacheGeneration oldGeneration{};
    ASSERT_TRUE(parser.getValidatedGeneration(oldGeneration));
    parser.clear();
    ASSERT_EQ(loadCss(parser, ".new { font-family: New; } @font-face { font-family: New; src: url(new.ttf); }"),
              CssParser::ParseResult::Complete);
    Storage.failNextRename(boundary ? stageFile().string() : cacheFile().string(),
                           boundary ? cacheFile().string() : previousFile().string());
    EXPECT_FALSE(parser.saveToCache(true));
    if (!boundary) EXPECT_EQ(readCache(), old);
    CssParser restarted(cachePath());
    restarted.enablePublisherFontCollection();
    ASSERT_EQ(restarted.inspectCache(), CssParser::CacheStatus::Complete);
    CssParser::CacheGeneration current{};
    ASSERT_TRUE(restarted.getValidatedGeneration(current));
    EXPECT_NE(current, oldGeneration);
    ASSERT_EQ(restarted.loadFromCache(), CssParser::CacheLoadResult::Complete);
    ASSERT_NE(restarted.publisherFonts(), nullptr);
    EXPECT_EQ(restarted.publisherFonts()->findFamily("old"), 0);
    const auto family = restarted.publisherFonts()->findFamily("new");
    ASSERT_NE(family, 0);
    EXPECT_EQ(restarted.resolveStyle("p", "new").fontFamily, family);
    EXPECT_EQ(restarted.publisherFonts()->path(*restarted.publisherFonts()->face(0)), "new.ttf");
  }
}

TEST_F(CssParserTest, CompactV20RequiresPublisherSourceRatherThanRulesOnlyUpgrade) {
  CssParser old(cachePath());
  ASSERT_EQ(loadCss(old, ".a { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(old.saveToCache(true));
  auto compact = readCache();
  ASSERT_GT(compact.size(), kCacheHeaderBytes);
  compact[0] = 20;
  compact.erase(compact.begin() + 4, compact.begin() + kCacheHeaderBytes);
  writeCache(compact, false);
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::NeedsPublisherSource);
  EXPECT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  EXPECT_EQ(readCache(), compact);
}

TEST_F(CssParserTest, PublisherScanWithoutFacesKeepsTheCompactRulesOnlyPayload) {
  const std::string css = ".a { font-family: Alpha; font-weight: bold; }"
                          ".b { font-family: Beta; font-weight: bold; }"
                          ".family-only { font-family: Other; }";
  CssParser baseline(cachePath());
  ASSERT_EQ(loadCss(baseline, css), CssParser::ParseResult::Complete);
  ASSERT_TRUE(baseline.saveToCache(true));
  const auto original = readCache();
  const auto rules = baseline.ruleCount();
  CssParser scanned(cachePath());
  scanned.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(scanned, css), CssParser::ParseResult::Complete);
  ASSERT_NE(scanned.publisherFonts(), nullptr);
  ASSERT_EQ(scanned.publisherFonts()->faceCount(), 0);
  ASSERT_TRUE(scanned.saveToCache(true));
  const auto result = readCache();
  ASSERT_EQ(result.size(), original.size());
  EXPECT_EQ(result[1] & 12, 4);  // Scanned, with no face payload.
  EXPECT_TRUE(std::equal(result.begin() + kCacheHeaderBytes, result.end(), original.begin() + kCacheHeaderBytes));
  EXPECT_GT(scanned.ruleCount(), rules);  // Live source rules remain available for later stylesheets.
  ASSERT_NE(scanned.publisherFonts(), nullptr);
  EXPECT_EQ(scanned.publisherFonts()->findFamily("Alpha"), 1);
  CssParser reopened(cachePath());
  reopened.enablePublisherFontCollection();
  ASSERT_EQ(reopened.inspectCache(), CssParser::CacheStatus::Complete);
  ASSERT_EQ(reopened.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(reopened.publisherFonts(), nullptr);
  EXPECT_EQ(reopened.ruleCount(), rules);
  EXPECT_EQ(reopened.resolveStyle("p", "a").fontWeight, CssFontWeight::Bold);
}

TEST_F(CssParserTest, NoFacePublicationKeepsLiveFamilyRulesForLaterStylesheets) {
  for (bool failFirstSave : {false, true}) {
    fs::remove_all(directory_);
    fs::create_directories(directory_);
    CssParser parser(cachePath());
    parser.enablePublisherFontCollection();
    ASSERT_EQ(loadCss(parser, ".named { font-family: A; }"), CssParser::ParseResult::Complete);
    ASSERT_NE(parser.publisherFonts(), nullptr);
    const auto family = parser.publisherFonts()->findFamily("A");
    ASSERT_NE(family, 0);
    if (failFirstSave) HalFile::writesBeforeFailure = 0;
    EXPECT_EQ(parser.saveToCache(true), !failFirstSave);
    EXPECT_EQ(parser.publisherFonts()->findFamily("A"), family);
    ASSERT_EQ(loadCss(parser, "@font-face { font-family: A; src: url(font.ttf); }"),
              CssParser::ParseResult::Complete);
    ASSERT_TRUE(parser.saveToCache(true));
    parser.clear();
    ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
    ASSERT_NE(parser.publisherFonts(), nullptr);
    EXPECT_EQ(parser.resolveStyle("p", "named").fontFamily, parser.publisherFonts()->findFamily("A"));
    EXPECT_EQ(parser.publisherFonts()->path(*parser.publisherFonts()->face(0)), "font.ttf");
  }
}

TEST_F(CssParserTest, PublisherInterruptedSourceCannotReplaceCompleteCache) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, ".saved { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto original = readCache();
  parser.clear();
  parser.enablePublisherFontCollection();
  const char css[] = "@font-face { font-family: A; src: url(font.ttf); }";
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto* text = static_cast<const char*>(raw);
    consume(context, reinterpret_cast<const uint8_t*>(text), 8);
    return false;
  };
  EXPECT_EQ(parser.loadFromChunks(producer, const_cast<char*>(css)), CssParser::ParseResult::Error);
  EXPECT_FALSE(parser.saveToCache(true));
  EXPECT_EQ(readCache(), original);
}

TEST_F(CssParserTest, PublisherFaceFlagRequiresNonemptyValidTable) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, ".a { font-weight: bold; }"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  auto cache = readCache();
  ASSERT_EQ(cache[1] & 12, 4);
  cache[1] |= 8;
  cache.insert(cache.begin() + kCacheHeaderBytes, {0, 0, 0});
  writeCache(cache);
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Invalid);
  EXPECT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Invalid);
}

TEST_F(CssParserTest, QuotedGenericWordCanNameAnEmbeddedFamily) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, ".named { font-family: \"serif\"; } .generic { font-family: serif; }"
                            "@font-face { font-family: \"serif\"; src: url(font.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(parser.resolveStyle("p", "named").fontFamily, parser.publisherFonts()->findFamily("serif"));
  EXPECT_NE(parser.resolveStyle("p", "named").fontFamily, 0);
  EXPECT_EQ(parser.resolveStyle("p", "generic").fontFamily, 0);
}

TEST_F(CssParserTest, PublisherQuotedFamiliesAndUrlsKeepExactBytesAndDelimiters) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    ".plain { font-family: \"A\"; } .spaced { font-family: \" A \"; }"
                    "@font-face { font-family: \"A\"; src: url(\"font(1);a.ttf\"); }"
                    "@font-face { font-family: \" A \"; src: url(\" font}/*x.ttf \" ); }"),
            CssParser::ParseResult::Complete);
  const auto* table = parser.publisherFonts();
  ASSERT_NE(table, nullptr);
  ASSERT_EQ(table->faceCount(), 2);
  const auto plain = parser.resolveStyle("p", "plain").fontFamily;
  const auto spaced = parser.resolveStyle("p", "spaced").fontFamily;
  EXPECT_NE(plain, spaced);
  EXPECT_EQ(table->family(plain), "A");
  EXPECT_EQ(table->family(spaced), " A ");
  EXPECT_EQ(table->source(*table->face(0)), "font(1);a.ttf");
  EXPECT_EQ(table->source(*table->face(1)), " font}/*x.ttf ");
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(parser.publisherFonts()->source(*parser.publisherFonts()->face(1)), " font}/*x.ttf ");
}

TEST_F(CssParserTest, PublisherFamilyNormalizesUnquotedSpacesAndEscapedQuotes) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    ".spaces { font-family: Open   Sans; } .escaped { font-family: \"A\\22 B\"; }"
                    "@font-face { font-family: \"Open Sans\"; src: url(space.ttf); }"
                    "@font-face { font-family: \"A\\\"B\"; src: url(quote.ttf); }"),
            CssParser::ParseResult::Complete);
  const auto* table = parser.publisherFonts();
  ASSERT_NE(table, nullptr);
  ASSERT_EQ(table->faceCount(), 2);
  const auto spaces = parser.resolveStyle("p", "spaces").fontFamily;
  const auto escaped = parser.resolveStyle("p", "escaped").fontFamily;
  EXPECT_EQ(table->family(spaces), "Open Sans");
  EXPECT_EQ(table->family(escaped), "A\"B");
  EXPECT_EQ(table->face(0)->family, spaces);
  EXPECT_EQ(table->face(1)->family, escaped);
}

TEST_F(CssParserTest, PublisherFamilyFallbackUsesFirstDeclaredAvailableFace) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    ".fallback { font-family: Missing, Available, serif; }"
                    ".stopped { font-family: Missing, serif, Available; }"
                    ".quoted { font-family: \"Missing, One\", Available; }"
                    "@font-face { font-family: Available; src: url(face.ttf); }"),
            CssParser::ParseResult::Complete);
  const auto* table = parser.publisherFonts();
  ASSERT_NE(table, nullptr);
  const auto available = table->findFamily("Available");
  ASSERT_NE(available, 0);
  const auto originalChoice = parser.resolveStyle("p", "fallback").fontFamilyChoice;
  ASSERT_NE(originalChoice, 0);
  EXPECT_EQ(table->choiceFamily(originalChoice, 0), table->findFamily("Missing"));
  EXPECT_EQ(table->choiceFamily(originalChoice, 1), available);
  EXPECT_EQ(parser.resolveStyle("p", "fallback").fontFamily, available);
  EXPECT_EQ(parser.resolveStyle("p", "stopped").fontFamily, 0);
  EXPECT_EQ(parser.resolveStyle("p", "quoted").fontFamily, available);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const auto restoredChoice = parser.resolveStyle("p", "fallback").fontFamilyChoice;
  ASSERT_NE(restoredChoice, 0);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(parser.publisherFonts()->choiceFamily(restoredChoice, 0), parser.publisherFonts()->findFamily("Missing"));
  EXPECT_EQ(parser.publisherFonts()->choiceFamily(restoredChoice, 1), available);
  EXPECT_EQ(parser.resolveStyle("p", "fallback").fontFamily, available);
  EXPECT_EQ(parser.resolveStyle("p", "stopped").fontFamily, 0);
  EXPECT_EQ(parser.resolveStyle("p", "quoted").fontFamily, available);
}

TEST_F(CssParserTest, TooManyPublisherFamilyAlternativesCannotPublishAsComplete) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  EXPECT_EQ(loadCss(parser, ".a { font-family: A,B,C,D,E,F,G,H,I; }"), CssParser::ParseResult::Partial);
  EXPECT_FALSE(parser.saveToCache(true));
}

TEST_F(CssParserTest, InlinePublisherFamiliesUseCheckedFaceTableAndOrderedFallback) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: Available; src: url(face.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  bool complete = false;
  const auto selected = CssParser::parseInlineStyle("font-family: Missing, Available, serif; font-weight: bold;",
                                                    &parser, &complete);
  ASSERT_TRUE(complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(selected.fontFamily, parser.publisherFonts()->findFamily("Available"));
  EXPECT_EQ(selected.fontWeight, CssFontWeight::Bold);
  const auto generic = CssParser::parseInlineStyle("font-family: Missing, serif, Available;", &parser, &complete);
  ASSERT_TRUE(complete);
  EXPECT_TRUE(generic.hasFontFamily());
  EXPECT_EQ(generic.fontFamily, 0);
  const auto incomplete = CssParser::parseInlineStyle("font-family: A,B,C,D,E,F,G,H,I;", &parser, &complete);
  EXPECT_FALSE(complete);
  EXPECT_FALSE(incomplete.hasFontFamily());
}

TEST_F(CssParserTest, MalformedUnquotedFontFaceFamilyCannotSelectQuotedName) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  EXPECT_EQ(loadCss(parser, ".a { font-family: \"A,B\"; }"
                            "@font-face { font-family: A,B; src: url(font.ttf); }"),
            CssParser::ParseResult::Partial);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(parser.publisherFonts()->faceCount(), 0);
  EXPECT_FALSE(parser.saveToCache(true));
}

TEST_F(CssParserTest, PartialPublisherScanIsNotUsedToBuildPublisherLayouts) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  const std::string css = ".a { font-family: A; font-weight: bold; } @font-face { font-family: A; src: url(" +
                          std::string(1100, 'a') + "); }";
  ASSERT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  ASSERT_TRUE(parser.saveToCache(false));
  const auto saved = readCache();
  CssParser restarted(cachePath());
  restarted.enablePublisherFontCollection();
  EXPECT_EQ(restarted.inspectCache(), CssParser::CacheStatus::Partial);
  EXPECT_EQ(restarted.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  EXPECT_EQ(readCache(), saved);
}

TEST_F(CssParserTest, InlinePublisherFallbackRetainsDeclaredSourceOrder) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: First; src: url(missing.ttf); }"
                            "@font-face { font-family: Second; src: url(valid.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  bool complete = false;
  const auto style = CssParser::parseInlineStyle("font-family: First, Second, serif;", &parser, &complete);
  ASSERT_TRUE(complete);
  ASSERT_NE(style.fontFamilyChoice, 0);
  const auto* table = parser.publisherFonts();
  ASSERT_NE(table, nullptr);
  EXPECT_EQ(table->choiceSize(style.fontFamilyChoice), 2);
  EXPECT_EQ(table->choiceFamily(style.fontFamilyChoice, 0), table->findFamily("First"));
  EXPECT_EQ(table->choiceFamily(style.fontFamilyChoice, 1), table->findFamily("Second"));
  const auto stopped = CssParser::parseInlineStyle("font-family: First, serif, Second;", &parser, &complete);
  ASSERT_TRUE(complete);
  EXPECT_EQ(stopped.fontFamilyChoice, 0);
  EXPECT_EQ(stopped.fontFamily, table->findFamily("First"));
}

TEST_F(CssParserTest, PublisherCacheRejectsUnknownOrderedChoiceReference) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, ".a { font-family: First, Second; }"
                            "@font-face { font-family: First; src: url(a.ttf); }"
                            "@font-face { font-family: Second; src: url(b.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  auto cache = readCache();
  size_t offset = kCacheHeaderBytes;
  ASSERT_EQ(cache[offset++], 2);  // Families.
  ASSERT_EQ(cache[offset++], 2);  // Faces.
  ASSERT_EQ(cache[offset++], 1);  // Ordered choices.
  for (int i = 0; i < 2; ++i) offset += 1 + cache[offset];
  for (int i = 0; i < 2; ++i) offset += 6 + cache[offset + 3];
  offset += 1 + cache[offset];  // Choice count and family indices.
  offset += sizeof(uint16_t);  // Style count.
  constexpr size_t styleBytes = 5 + kStyleLengthFieldCount * kStyleLengthBytes + 6 + 13 + sizeof(uint32_t);
  ASSERT_LT(offset + styleBytes, cache.size());
  cache[offset + styleBytes] = 0xff;  // Choice 63 does not exist.
  writeCache(cache);
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Invalid);
  EXPECT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Invalid);
}

TEST_F(CssParserTest, PublisherQuotedDeclarationDelimitersStayInTheFamilyAcrossChunks) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  const std::string css = ".first { font-family: \"A;{B}/*C\"; font-weight: bold; }"
                          "@font-face { font-family: \"A;{B}/*C\"; src: url(font.ttf); }";
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    for (const char c : *static_cast<const std::string*>(raw))
      if (!consume(context, reinterpret_cast<const uint8_t*>(&c), 1)) return false;
    return true;
  };
  ASSERT_EQ(parser.loadFromChunks(producer, const_cast<std::string*>(&css)), CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  const auto family = parser.publisherFonts()->findFamily("A;{B}/*C");
  ASSERT_NE(family, 0);
  EXPECT_EQ(parser.resolveStyle("p", "first").fontFamily, family);
  bool complete = false;
  const auto inlineStyle = CssParser::parseInlineStyle("font-family: \"A;{B}/*C\"; font-style: italic", &parser, &complete);
  EXPECT_TRUE(complete);
  EXPECT_EQ(inlineStyle.fontFamily, family);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(parser.resolveStyle("p", "first").fontFamily, family);
}

TEST_F(CssParserTest, PublisherEscapedDelimitersDoNotEndUnquotedDeclarations) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    ".first { font-family: A\\;B; }"
                    "@font-face { font-family: A\\;B; src: url(font.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  const auto family = parser.publisherFonts()->findFamily("A;B");
  ASSERT_NE(family, 0);
  EXPECT_EQ(parser.resolveStyle("p", "first").fontFamily, family);
}

TEST_F(CssParserTest, RepeatedIdenticalPublisherFacesDoNotExhaustFaceBudget) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  std::string css;
  for (int i = 0; i < 40; ++i)
    css += "@font-face { font-family: A; font-weight: 400; src: url(font.ttf); }";
  css += "@font-face { font-family: A; font-weight: 400; src: url(other.ttf); }";
  ASSERT_EQ(loadCss(parser, css), CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 2);
  EXPECT_EQ(parser.publisherFonts()->source(*parser.publisherFonts()->face(0)), "font.ttf");
  EXPECT_EQ(parser.publisherFonts()->source(*parser.publisherFonts()->face(1)), "other.ttf");
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 2);
}

TEST_F(CssParserTest, PublisherFaceCoalescingKeepsDistinctBasesAndRuleOrder) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& css = *static_cast<const std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(css.data()), css.size());
  };
  std::string a = "@font-face { font-family: A; src: url(font.ttf); } p { font-weight: bold; }";
  std::string b = "@font-face { font-family: A; src: url(font.ttf); } p { font-weight: normal; }";
  ASSERT_EQ(parser.loadFromChunks(producer, &a, "a/"), CssParser::ParseResult::Complete);
  ASSERT_EQ(parser.loadFromChunks(producer, &b, "b/"), CssParser::ParseResult::Complete);
  ASSERT_EQ(parser.loadFromChunks(producer, &a, "a/"), CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 2);
  EXPECT_EQ(parser.publisherFonts()->base(*parser.publisherFonts()->face(0)), "a/");
  EXPECT_EQ(parser.publisherFonts()->base(*parser.publisherFonts()->face(1)), "b/");
  EXPECT_EQ(parser.resolveStyle("p", "").fontWeight, CssFontWeight::Bold);
}

TEST_F(CssParserTest, RepeatedPublisherStylesheetsPreserveCascadeWithoutExhaustingRules) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& css = *static_cast<const std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(css.data()), css.size());
  };
  std::string css = "@font-face { font-family: A; src: url(font.ttf); }";
  for (int i = 0; i < 16; ++i)
    css += ".c" + std::to_string(i) + " { font-family: A; font-weight: bold; }";
  for (int i = 0; i < 100; ++i)
    ASSERT_EQ(parser.loadFromChunks(producer, &css, "same/"), CssParser::ParseResult::Complete) << i;
  EXPECT_EQ(parser.ruleCount(), 16u);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(parser.publisherFonts()->faceCount(), 1);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 16u);
  EXPECT_EQ(parser.resolveStyle("p", "c1").fontWeight, CssFontWeight::Bold);
}

TEST_F(CssParserTest, RepeatedIdenticalPublisherRuleMovesAfterConflictingSelector) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, ".a { font-weight: bold; } .b { font-weight: normal; } .a { font-weight: bold; }"),
            CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 2u);
  EXPECT_EQ(parser.resolveStyle("p", "a b").fontWeight, CssFontWeight::Bold);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(parser.resolveStyle("p", "a b").fontWeight, CssFontWeight::Bold);
}

TEST_F(CssParserTest, PublisherRuleCoalescingMatchesUncoalescedCascade) {
  const char* selectors[] = {"p", ".a", ".b", "p.a", ".a.b", "div p", ".outer p", "p.a:first-letter"};
  const char* declarations[] = {"font-weight:bold", "font-weight:normal", "font-style:italic", "font-style:normal",
                                "text-align:left", "text-align:right", "font-weight:bold;font-style:italic"};
  uint32_t random = 0x7e813a51;
  const auto next = [&]() { random = random * 1664525u + 1013904223u; return random; };
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& css = *static_cast<const std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(css.data()), css.size());
  };
  for (int trial = 0; trial < 200; ++trial) {
    std::string css;
    for (int i = 0; i < 80; ++i)
      css += std::string(selectors[next() % 8]) + "{" + declarations[(next() >> 8) % 7] + "}";
    CssParser baseline(cachePath()), compact(cachePath());
    compact.enablePublisherFontCollection();
    ASSERT_EQ(baseline.loadFromChunks(producer, &css), CssParser::ParseResult::Complete);
    ASSERT_EQ(compact.loadFromChunks(producer, &css), CssParser::ParseResult::Complete);
    const CssAncestor ancestors[] = {CssParser::makeAncestor("div", "outer", "")};
    for (const char* classes : {"", "a", "b", "a b"}) {
      for (bool first : {false, true}) {
        const auto expected = baseline.resolveStyle("p", classes, "", ancestors, 1, first);
        const auto actual = compact.resolveStyle("p", classes, "", ancestors, 1, first);
        EXPECT_EQ(actual.hasFontWeight(), expected.hasFontWeight()) << trial;
        EXPECT_EQ(actual.fontWeight, expected.fontWeight) << trial;
        EXPECT_EQ(actual.hasFontStyle(), expected.hasFontStyle()) << trial;
        EXPECT_EQ(actual.fontStyle, expected.fontStyle) << trial;
        EXPECT_EQ(actual.hasTextAlign(), expected.hasTextAlign()) << trial;
        EXPECT_EQ(actual.textAlign, expected.textAlign) << trial;
      }
    }
  }
}

TEST_F(CssParserTest, RepeatedPublisherRuleCanMoveAtRuleCapacity) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& css = *static_cast<const std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(css.data()), css.size());
  };
  std::string css;
  for (int i = 0; i < 1500; ++i) css += ".c" + std::to_string(i) + "{font-weight:bold;}";
  ASSERT_EQ(parser.loadFromChunks(producer, &css), CssParser::ParseResult::Complete);
  ASSERT_EQ(parser.ruleCount(), 1500u);
  std::string repeated = ".c0{font-weight:bold;}";
  EXPECT_EQ(parser.loadFromChunks(producer, &repeated), CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 1500u);
  EXPECT_EQ(parser.resolveStyle("p", "c0").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(parser.resolveStyle("p", "c1499").fontWeight, CssFontWeight::Bold);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 1500u);
  EXPECT_EQ(parser.resolveStyle("p", "c0").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(parser.resolveStyle("p", "c1499").fontWeight, CssFontWeight::Bold);
}

TEST_F(CssParserTest, MovedPublisherRuleStillMergesAdjacentDeclarationsAndReloads) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, ".a{font-weight:bold}.b{font-style:italic}.a{font-weight:normal}"
                            ".c{font-style:normal}.a{font-weight:bold}.a{font-style:italic}"),
            CssParser::ParseResult::Complete);
  const auto expected = parser.resolveStyle("p", "a");
  EXPECT_EQ(expected.fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(expected.fontStyle, CssFontStyle::Italic);
  ASSERT_TRUE(parser.saveToCache(true));
  EXPECT_EQ(parser.inspectCache(), CssParser::CacheStatus::Complete);
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const auto actual = parser.resolveStyle("p", "a");
  EXPECT_EQ(actual.fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(actual.fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, PublisherRuleCoalescingComparesCollidingSelectorBytesExactly) {
  // These synthetic class names share the parser's FNV-1a 32-bit hash.
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, ".afcatowjo{font-weight:bold}.emevvljcx{font-weight:bold}"
                            ".afcatowjo{font-weight:bold}"), CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 2u);
  EXPECT_EQ(parser.resolveStyle("p", "afcatowjo").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(parser.resolveStyle("p", "emevvljcx").fontWeight, CssFontWeight::Bold);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 2u);
}

TEST_F(CssParserTest, PublisherFaceNumericWeightSurvivesCacheRoundTrip) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    "@font-face { font-family: A; font-weight: 100; src: url(thin.ttf); }"
                    "@font-face { font-family: A; font-weight: 400; src: url(regular.ttf); }"
                    "@font-face { font-family: A; font-weight: 700; font-style: italic; src: url(bold.ttf); }"
                    "@font-face { font-family: A; font-weight: 100 900; src: url(range.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 3);
  EXPECT_EQ(parser.publisherFonts()->face(0)->weight, 100);
  EXPECT_EQ(parser.publisherFonts()->face(1)->weight, 400);
  EXPECT_EQ(parser.publisherFonts()->face(2)->weight, 700);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 3);
  EXPECT_EQ(parser.publisherFonts()->face(0)->weight, 100);
  EXPECT_EQ(parser.publisherFonts()->face(1)->weight, 400);
  EXPECT_EQ(parser.publisherFonts()->face(2)->weight, 700);
}

TEST_F(CssParserTest, PublisherRestrictedFacesAreNotUsedAsUnrestrictedFonts) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    "@font-face { font-family: A; unicode-range: U+000-0ff; src: url(subset.ttf); }"
                    "@font-face { font-family: A; font-stretch: condensed; src: url(condensed.ttf); }"
                    "@font-face { font-family: A; font-weight: 100 900; src: url(variable.ttf); }"
                    "@font-face { font-family: A; src: url(full.ttf); }"), CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 1);
  EXPECT_EQ(parser.publisherFonts()->source(*parser.publisherFonts()->face(0)), "full.ttf");
}

TEST_F(CssParserTest, PublisherFaceUsesFinalSupportedDescriptorValues) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    "@font-face { font-family: A; font-weight: 100 900; font-weight: 700; "
                    "font-style: oblique 15deg; font-style: italic; "
                    "font-stretch: condensed; font-stretch: normal; src: url(valid.ttf); }"
                    "@font-face { font-family: A; font-weight: 400; font-weight: 100 900; src: url(range.ttf); }"
                    "@font-face { font-family: A; font-style: normal; font-style: oblique 15deg; src: url(angle.ttf); }"
                    "@font-face { font-family: A; font-stretch: normal; font-stretch: condensed; src: url(narrow.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 1);
  const auto* face = parser.publisherFonts()->face(0);
  EXPECT_EQ(parser.publisherFonts()->source(*face), "valid.ttf");
  EXPECT_EQ(face->weight, 700);
  EXPECT_EQ(face->style, 3);
}

TEST_F(CssParserTest, UnsupportedPublisherFaceFallsThroughToAvailableFamilyAfterCacheReload) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    ".named { font-family: Subset, Full, serif; }"
                    "@font-face { font-family: Subset; unicode-range: U+000-0ff; src: url(subset.ttf); }"
                    "@font-face { font-family: Full; font-weight: 400; src: url(full.ttf); }"),
            CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  ASSERT_EQ(parser.publisherFonts()->faceCount(), 1);
  const auto full = parser.publisherFonts()->findFamily("Full");
  EXPECT_EQ(parser.resolveStyle("p", "named").fontFamily, full);
  ASSERT_TRUE(parser.saveToCache(true));
  parser.clear();
  ASSERT_EQ(parser.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(parser.resolveStyle("p", "named").fontFamily, full);
}

TEST_F(CssParserTest, PublisherPrepassSkipsNoFaceBooksWithoutReadingOrAllocatingExpat) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "p { font-family: Reader; }"), CssParser::ParseResult::Complete);
  PublisherFontPrepass discovery(parser, false);
  EXPECT_EQ(discovery.status(), PublisherFontPrepass::Status::Skipped);
  EXPECT_EQ(discovery.expatPeakBytes(), 0u);
  EXPECT_EQ(discovery.families(), 0u);
}

TEST_F(CssParserTest, PublisherPrepassDiscoversStylesAndInlineFallbackWithoutInterningChoices) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    "@font-face { font-family: A; src: url(a.ttf); }"
                    "@font-face { font-family: B; src: url(b.ttf); }"
                    "@font-face { font-family: C; src: url(c.ttf); }"
                    "div .target { font-family: A, B; }"), CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  const auto choices = parser.publisherFonts()->choiceCount();
  const auto a = parser.publisherFonts()->findFamily("A");
  const auto b = parser.publisherFonts()->findFamily("B");
  const auto c = parser.publisherFonts()->findFamily("C");
  const std::string html = "<html><body><div><p class='target' style='font-family: C, serif, B'>x</p></div></body></html>";
  PublisherFontPrepass discovery(parser, false);
  ASSERT_EQ(discovery.status(), PublisherFontPrepass::Status::Active);
  for (size_t i = 0; i < html.size(); ++i)
    ASSERT_NE(discovery.feed(reinterpret_cast<const uint8_t*>(html.data() + i), 1, i + 1 == html.size()),
              PublisherFontPrepass::Status::Unavailable);
  EXPECT_EQ(discovery.status(), PublisherFontPrepass::Status::Complete);
  EXPECT_EQ(discovery.families(), (uint64_t(1) << (a - 1)) | (uint64_t(1) << (b - 1)) | (uint64_t(1) << (c - 1)));
  EXPECT_EQ(parser.publisherFonts()->choiceCount(), choices);
  EXPECT_LE(discovery.expatPeakBytes(), PublisherFontPrepass::EXPAT_BUDGET);
  EXPECT_EQ(discovery.expatLiveBytes(), 0u);
}

TEST_F(CssParserTest, PublisherPrepassConservativelyDiscoversRequestedStyles) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: A; src: url(a.ttf); } p { font-family: A; } "
                            ".emph { font-style: italic; } .drop::first-letter { font-weight: bold; }"), CssParser::ParseResult::Complete);
  const auto discover = [&](const std::string& html) {
    PublisherFontPrepass pass(parser, false);
    EXPECT_EQ(pass.feed(reinterpret_cast<const uint8_t*>(html.data()), html.size(), true),
              PublisherFontPrepass::Status::Complete);
    return pass.styles();
  };
  EXPECT_EQ(discover("<p>Text</p>"), 0x1);
  EXPECT_EQ(discover("<p><b>Text</b></p>"), 0x3);
  EXPECT_EQ(discover("<p class='emph'>Text</p>"), 0x5);
  EXPECT_EQ(discover("<p class='drop'>Text</p>"), 0x3);
  EXPECT_EQ(discover("<table><tr><th>Title</th></tr></table>"), 0x3);
  EXPECT_EQ(discover("<p><strong>A</strong><em>B</em></p>"), 0xf);
  EXPECT_EQ(discover("<div><h1>Heading</h1><img alt='fallback'/></div>"), 0xf);
  EXPECT_EQ(discover(R"(<p style="font-family: &quot;A;B&quot;; font-weight: bold">Text</p>)"), 0x3);
  PublisherFontPrepass focus(parser, true);
  const std::string html = "<p class='emph'>Text</p>";
  ASSERT_EQ(focus.feed(reinterpret_cast<const uint8_t*>(html.data()), html.size(), true),
            PublisherFontPrepass::Status::Complete);
  EXPECT_EQ(focus.styles(), 0xf);
}

TEST_F(CssParserTest, PublisherPrepassUsesExactAncestorsForCollidingClasses) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser,
                    "@font-face{font-family:A;src:url(a.ttf)}@font-face{font-family:B;src:url(b.ttf)}"
                    ".qvfppvbfh p{font-family:A}.wccbhyexz p{font-family:B}"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.hasContextualRules());
  const auto a = parser.publisherFonts()->findFamily("A");
  const auto b = parser.publisherFonts()->findFamily("B");
  ASSERT_NE(a, b);
  const CssAncestor hashed[] = {CssParser::makeAncestor("div", "qvfppvbfh", "")};
  EXPECT_EQ(parser.resolveStyle("p", "", "", hashed, 1).fontFamily, b); // Existing non-publisher behavior.
  CssExactAncestors exact;
  ASSERT_EQ(exact.push("div", "", "qvfppvbfh"), CssExactAncestors::Result::Ready);
  CssStyle output;
  ASSERT_TRUE(parser.resolvePublisherStyle("p", "", "", exact, 1, output));
  EXPECT_EQ(output.fontFamily, a);
  EXPECT_FALSE(parser.resolvePublisherStyle("p", "", "", exact, 0, output));
  const std::string html = "<div class='qvfppvbfh'><p>text</p></div>";
  PublisherFontPrepass pass(parser, false);
  ASSERT_EQ(pass.feed(reinterpret_cast<const uint8_t*>(html.data()), html.size(), true),
            PublisherFontPrepass::Status::Complete);
  EXPECT_EQ(pass.families(), uint64_t(1) << (a - 1));
}

TEST_F(CssParserTest, PublisherExactContextMatchesNestedChildAndCaseInsensitively) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face{font-family:A;src:url(a.ttf)} .outer > div.inner p{font-family:A}"),
            CssParser::ParseResult::Complete);
  CssExactAncestors exact;
  ASSERT_EQ(exact.push("section", "", "OUTER"), CssExactAncestors::Result::Ready);
  ASSERT_EQ(exact.push("DIV", "", "INNER"), CssExactAncestors::Result::Ready);
  CssStyle output;
  ASSERT_TRUE(parser.resolvePublisherStyle("p", "", "", exact, 2, output));
  EXPECT_EQ(output.fontFamily, parser.publisherFonts()->findFamily("A"));
  EXPECT_TRUE(exact.pop());
  ASSERT_TRUE(parser.resolvePublisherStyle("p", "", "", exact, 1, output));
  EXPECT_EQ(output.fontFamily, 0);
}

TEST_F(CssParserTest, PublisherPrepassWithoutContextDoesNotApplyAncestorLimits) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face{font-family:A;src:url(a.ttf)} p{font-family:A}"),
            CssParser::ParseResult::Complete);
  ASSERT_FALSE(parser.hasContextualRules());
  std::string html;
  for (int i = 0; i < 17; ++i) html += "<div class='a b c d e'>";
  html += "<p>text</p>";
  for (int i = 0; i < 17; ++i) html += "</div>";
  PublisherFontPrepass pass(parser, false);
  ASSERT_EQ(pass.feed(reinterpret_cast<const uint8_t*>(html.data()), html.size(), true),
            PublisherFontPrepass::Status::Complete);
  EXPECT_NE(pass.families(), 0u);
  EXPECT_EQ(pass.ancestorRetainedBytes(), 0u);
}

TEST_F(CssParserTest, PublisherPrepassRejectsUnrepresentableAncestorContext) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face{font-family:A;src:url(a.ttf)} div p{font-family:A}"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(parser.saveToCache(true));
  const auto oldCache = readCache();
  std::string deep;
  for (int i = 0; i < 17; ++i) deep += "<div>";
  deep += "<p>text</p>";
  for (int i = 0; i < 17; ++i) deep += "</div>";
  for (const std::string input : {std::string("<div class='a b c d e'><p>text</p></div>"), deep}) {
    PublisherFontPrepass pass(parser, false);
    EXPECT_EQ(pass.feed(reinterpret_cast<const uint8_t*>(input.data()), input.size(), true),
              PublisherFontPrepass::Status::Unavailable);
    EXPECT_EQ(pass.families(), 0u);
    EXPECT_EQ(readCache(), oldCache);
  }
}

TEST_F(CssParserTest, PublisherPrepassReleasesAncestorStorageBeforeFontLoading) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face{font-family:A;src:url(a.ttf)} div p{font-family:A}"),
            CssParser::ParseResult::Complete);
  const std::string start = "<div>", finish = "<p>text</p></div>";
  for (bool valid : {false, true}) {
    PublisherFontPrepass pass(parser, false);
    ASSERT_EQ(pass.feed(reinterpret_cast<const uint8_t*>(start.data()), start.size(), false),
              PublisherFontPrepass::Status::Active);
    EXPECT_GT(pass.ancestorRetainedBytes(), 0u);
    const std::string tail = valid ? finish : "<p class='a b c d e'>text</p></div>";
    EXPECT_EQ(pass.feed(reinterpret_cast<const uint8_t*>(tail.data()), tail.size(), true),
              valid ? PublisherFontPrepass::Status::Complete : PublisherFontPrepass::Status::Unavailable);
    EXPECT_EQ(pass.ancestorRetainedBytes(), 0u);
    EXPECT_EQ(pass.expatLiveBytes(), 0u);
  }
}

TEST_F(CssParserTest, PublisherPrepassMemoryFailureDiscardsPartialResultsAndCanRetry) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: A; src: url(a.ttf); } p { font-family: A; }"),
            CssParser::ParseResult::Complete);
  const auto choices = parser.publisherFonts()->choiceCount();
  PublisherFontPrepass failed(parser, false);
  std::string prefix = "<html><body><p>visible</p><p class='";
  ASSERT_EQ(failed.feed(reinterpret_cast<const uint8_t*>(prefix.data()), prefix.size(), false),
            PublisherFontPrepass::Status::Active);
  std::string chunk(PublisherFontPrepass::MAX_CHUNK, 'a');
  while (failed.status() == PublisherFontPrepass::Status::Active)
    failed.feed(reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size(), false);
  EXPECT_EQ(failed.status(), PublisherFontPrepass::Status::Unavailable);
  EXPECT_EQ(failed.families(), 0u);
  EXPECT_LE(failed.expatPeakBytes(), PublisherFontPrepass::EXPAT_BUDGET);
  EXPECT_EQ(failed.expatLiveBytes(), 0u);
  EXPECT_EQ(parser.publisherFonts()->choiceCount(), choices);
  PublisherFontPrepass retry(parser, false);
  const std::string good = "<html><body><p>visible</p></body></html>";
  EXPECT_EQ(retry.feed(reinterpret_cast<const uint8_t*>(good.data()), good.size(), true),
            PublisherFontPrepass::Status::Complete);
  EXPECT_NE(retry.families(), 0u);
  EXPECT_EQ(retry.expatLiveBytes(), 0u);
}

TEST_F(CssParserTest, PublisherPrepassInterleavesIndependentParserBudgets) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: A; src: url(a.ttf); } p { font-family: A; }"),
            CssParser::ParseResult::Complete);
  PublisherFontPrepass first(parser, false), second(parser, false);
  const std::string start = "<html><body><p>", end = "text</p></body></html>";
  EXPECT_EQ(first.feed(reinterpret_cast<const uint8_t*>(start.data()), start.size(), false), PublisherFontPrepass::Status::Active);
  EXPECT_EQ(second.feed(reinterpret_cast<const uint8_t*>(start.data()), start.size(), false), PublisherFontPrepass::Status::Active);
  EXPECT_EQ(second.feed(reinterpret_cast<const uint8_t*>(end.data()), end.size(), true), PublisherFontPrepass::Status::Complete);
  EXPECT_EQ(first.feed(reinterpret_cast<const uint8_t*>(end.data()), end.size(), true), PublisherFontPrepass::Status::Complete);
  EXPECT_EQ(first.families(), second.families());
  EXPECT_EQ(first.expatLiveBytes(), 0u);
  EXPECT_EQ(second.expatLiveBytes(), 0u);
}

TEST_F(CssParserTest, PublisherPrepassSeparateThreadsDoNotShareAllocationBudgets) {
  CssParser parser(cachePath());
  parser.enablePublisherFontCollection();
  ASSERT_EQ(loadCss(parser, "@font-face { font-family: A; src: url(a.ttf); } p { font-family: A; }"),
            CssParser::ParseResult::Complete);
  PublisherFontPrepass first(parser, false), second(parser, false);
  std::string html = "<html><body>";
  for (int i = 0; i < 1000; ++i) html += "<p>Text</p>";
  html += "</body></html>";
  const auto consume = [&](PublisherFontPrepass& discovery) {
    for (size_t i = 0; i < html.size(); i += PublisherFontPrepass::MAX_CHUNK) {
      const auto count = std::min(PublisherFontPrepass::MAX_CHUNK, html.size() - i);
      if (discovery.feed(reinterpret_cast<const uint8_t*>(html.data() + i), count, i + count == html.size()) ==
          PublisherFontPrepass::Status::Unavailable) return;
    }
  };
  std::thread a(consume, std::ref(first)), b(consume, std::ref(second));
  a.join(); b.join();
  EXPECT_EQ(first.status(), PublisherFontPrepass::Status::Complete);
  EXPECT_EQ(second.status(), PublisherFontPrepass::Status::Complete);
  EXPECT_EQ(first.families(), second.families());
  EXPECT_NE(first.families(), 0u);
  EXPECT_EQ(first.expatLiveBytes(), 0u);
  EXPECT_EQ(second.expatLiveBytes(), 0u);
}
