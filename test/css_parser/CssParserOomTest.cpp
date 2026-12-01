#include <gtest/gtest.h>
#include <new>

#include "CssParser.h"
#include "PublisherFontSources.h"
#include "PublisherFontPrepass.h"

namespace { bool failNextNothrow = false; bool failNextArrayNothrow = false; int failArrayAfter = -1; }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  if (failNextNothrow) { failNextNothrow = false; return nullptr; }
  try { return ::operator new(size); } catch (...) { return nullptr; }
}
void operator delete(void* ptr, const std::nothrow_t&) noexcept { ::operator delete(ptr); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  if (failArrayAfter == 0) { failArrayAfter = -1; return nullptr; }
  if (failArrayAfter > 0) --failArrayAfter;
  if (failNextArrayNothrow) { failNextArrayNothrow = false; return nullptr; }
  if (failNextNothrow) { failNextNothrow = false; return nullptr; }
  try { return ::operator new[](size); } catch (...) { return nullptr; }
}
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { ::operator delete[](ptr); }

TEST(CssParserStream, ScratchAllocationFailureStopsBeforeReading) {
  CssParser parser("unused");
  bool called = false;
  auto producer = [](void* context, CssParser::ChunkConsumer, void*) {
    *static_cast<bool*>(context) = true;
    return true;
  };
  failNextNothrow = true;
  const auto result = parser.loadFromChunks(producer, &called);
  failNextNothrow = false;
  EXPECT_EQ(result, CssParser::ParseResult::Error);
  EXPECT_FALSE(called);
  EXPECT_TRUE(parser.empty());
}

TEST(CssParserStream, PublisherTableAllocationFailureIsRetryableAndNeverPublished) {
  CssParser parser("unused");
  parser.enablePublisherFontCollection();
  struct Source { const char* text; bool fail; } source{"@font-face { font-family: A; src: url(font.ttf); }", true};
  auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    auto& input = *static_cast<Source*>(raw);
    if (input.fail) failNextNothrow = true;  // Parser scratch has already been allocated.
    return consume(context, reinterpret_cast<const uint8_t*>(input.text), strlen(input.text));
  };
  EXPECT_EQ(parser.loadFromChunks(producer, &source), CssParser::ParseResult::Partial);
  EXPECT_FALSE(failNextNothrow);
  EXPECT_EQ(parser.publisherFonts(), nullptr);
  EXPECT_FALSE(parser.saveToCache(true));
  parser.clear();
  source.fail = false;
  EXPECT_EQ(parser.loadFromChunks(producer, &source), CssParser::ParseResult::Complete);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_EQ(parser.publisherFonts()->faceCount(), 1);
}

TEST(CssParserStream, NoFaceCompactionFailureKeepsTheCollectedRules) {
  CssParser parser("unused");
  parser.enablePublisherFontCollection();
  const char css[] = ".a { font-family: Named; font-weight: bold; }";
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto* text = static_cast<const char*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(text), strlen(text));
  };
  ASSERT_EQ(parser.loadFromChunks(producer, const_cast<char*>(css)), CssParser::ParseResult::Complete);
  ASSERT_EQ(parser.ruleCount(), 1);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  failNextNothrow = true;
  EXPECT_FALSE(parser.saveToCache(true));
  EXPECT_FALSE(failNextNothrow);
  EXPECT_EQ(parser.ruleCount(), 1);
  ASSERT_NE(parser.publisherFonts(), nullptr);
  EXPECT_NE(parser.publisherFonts()->findFamily("Named"), 0);
  EXPECT_TRUE(parser.resolveStyle("p", "a").hasFontFamily());
}

TEST(CssParserStream, PublisherScratchFailureCannotPublishACompleteScan) {
  CssParser parser("unused");
  parser.enablePublisherFontCollection();
  bool called = false;
  auto producer = [](void* context, CssParser::ChunkConsumer, void*) {
    *static_cast<bool*>(context) = true;
    return true;
  };
  failNextNothrow = true;
  EXPECT_EQ(parser.loadFromChunks(producer, &called), CssParser::ParseResult::Error);
  EXPECT_FALSE(called);
  EXPECT_FALSE(parser.saveToCache(true));
}

TEST(PublisherFontSources, AllocationFailuresPreservePriorPlanAndCanRetry) {
  PublisherFontTable first, replacement;
  uint8_t family = 0;
  ASSERT_EQ(first.internFamily("A", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(first.addFace(family, 0, "OPS/", "old.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(replacement.internFamily("B", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(replacement.addFace(family, 0, "OPS/", "new.ttf"), PublisherFontTable::Result::Ok);
  PublisherFontSources plan;
  ASSERT_EQ(plan.build(first), PublisherFontSources::Result::Ok);
  failNextNothrow = true;
  EXPECT_EQ(plan.build(replacement), PublisherFontSources::Result::OutOfMemory);
  EXPECT_EQ(plan.paths()[0], "OPS/old.ttf");
  failNextArrayNothrow = true;
  EXPECT_EQ(plan.build(replacement), PublisherFontSources::Result::OutOfMemory);
  EXPECT_EQ(plan.paths()[0], "OPS/old.ttf");
  ASSERT_EQ(plan.build(replacement), PublisherFontSources::Result::Ok);
  EXPECT_EQ(plan.paths()[0], "OPS/new.ttf");
}

TEST(CssParserStream, PublisherRuleOrderAllocationFailureKeepsEarlierRulesAndAllowsRetry) {
  CssParser parser("unused");
  parser.enablePublisherFontCollection();
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    auto* text = static_cast<std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(text->data()), text->size());
  };
  std::string first = ".a{font-weight:bold}.b{font-style:italic}";
  ASSERT_EQ(parser.loadFromChunks(producer, &first), CssParser::ParseResult::Complete);
  std::string duplicate = ".a{font-weight:bold}";
  auto failProducer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    auto* text = static_cast<std::string*>(raw);
    failNextArrayNothrow = true;
    return consume(context, reinterpret_cast<const uint8_t*>(text->data()), text->size());
  };
  EXPECT_EQ(parser.loadFromChunks(failProducer, &duplicate), CssParser::ParseResult::Partial);
  EXPECT_FALSE(failNextArrayNothrow);
  EXPECT_EQ(parser.ruleCount(), 2u);
  EXPECT_EQ(parser.resolveStyle("p", "a").fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(parser.saveToCache(true));
  parser.clear();
  EXPECT_EQ(parser.loadFromChunks(producer, &first), CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.loadFromChunks(producer, &duplicate), CssParser::ParseResult::Complete);
}

TEST(CssParserStream, PublisherRuleOrderGrowthFailurePreservesEarlierEntries) {
  CssParser parser("unused");
  parser.enablePublisherFontCollection();
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    auto* text = static_cast<std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(text->data()), text->size());
  };
  std::string rules;
  for (int i = 0; i < 32; ++i) rules += ".c" + std::to_string(i) + "{font-weight:bold}";
  ASSERT_EQ(parser.loadFromChunks(producer, &rules), CssParser::ParseResult::Complete);
  std::string duplicate = ".c0{font-weight:bold}";
  ASSERT_EQ(parser.loadFromChunks(producer, &duplicate), CssParser::ParseResult::Complete);
  const auto failProducer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    auto* text = static_cast<std::string*>(raw);
    failArrayAfter = 1; // Grow selector index, then fail the corresponding order table.
    return consume(context, reinterpret_cast<const uint8_t*>(text->data()), text->size());
  };
  std::string extra = ".extra{font-style:italic}";
  EXPECT_EQ(parser.loadFromChunks(failProducer, &extra), CssParser::ParseResult::Partial);
  EXPECT_EQ(failArrayAfter, -1);
  EXPECT_EQ(parser.ruleCount(), 32u);
  EXPECT_EQ(parser.resolveStyle("p", "c0").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(parser.resolveStyle("p", "c31").fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(parser.saveToCache(true));
}

TEST(CssParserStream, RuleOrderTableIsLazyAndOnlyUsedForPublisherDuplicates) {
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    auto* text = static_cast<std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(text->data()), text->size());
  };
  const auto noArrayProducer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    auto* text = static_cast<std::string*>(raw);
    failNextArrayNothrow = true;
    return consume(context, reinterpret_cast<const uint8_t*>(text->data()), text->size());
  };
  for (bool publisher : {false, true}) {
    CssParser parser("unused");
    if (publisher) parser.enablePublisherFontCollection();
    std::string first = ".a{font-weight:bold}.b{font-style:italic}";
    ASSERT_EQ(parser.loadFromChunks(producer, &first), CssParser::ParseResult::Complete);
    std::string unique = ".c{font-weight:bold}";
    EXPECT_EQ(parser.loadFromChunks(noArrayProducer, &unique), CssParser::ParseResult::Complete);
    EXPECT_TRUE(failNextArrayNothrow);
    failNextArrayNothrow = false;
    if (!publisher) {
      std::string repeated = ".a{font-weight:bold}";
      EXPECT_EQ(parser.loadFromChunks(noArrayProducer, &repeated), CssParser::ParseResult::Complete);
      EXPECT_TRUE(failNextArrayNothrow);
      failNextArrayNothrow = false;
    }
  }
}

#include "CssExactAncestors.h"

TEST(CssExactAncestors, AllocationFailurePreservesExistingFramesAndCanRetry) {
  CssExactAncestors stack;
  ASSERT_EQ(stack.push("div", "id", "a b"), CssExactAncestors::Result::Ready);
  EXPECT_EQ(stack.depth(), 1u);
  EXPECT_EQ(stack.tag(0), "div");
  EXPECT_EQ(stack.classAt(0, 1), "b");
  const auto used = stack.usedBytes();
  failNextArrayNothrow = true;
  std::string large(256, 'x');
  EXPECT_EQ(stack.push(large, large, ""), CssExactAncestors::Result::OutOfMemory);
  EXPECT_FALSE(failNextArrayNothrow);
  EXPECT_EQ(stack.depth(), 1u);
  EXPECT_EQ(stack.usedBytes(), used);
  EXPECT_EQ(stack.id(0), "id");
  ASSERT_EQ(stack.push(large, large, ""), CssExactAncestors::Result::Ready);
  EXPECT_EQ(stack.tag(0), "div");
  EXPECT_EQ(stack.tag(1), large);
  EXPECT_TRUE(stack.pop());
  EXPECT_EQ(stack.depth(), 1u);
  EXPECT_EQ(stack.usedBytes(), used);
}

TEST(CssExactAncestors, BoundedDepthClassesAndLongTokensFailClosed) {
  CssExactAncestors stack;
  EXPECT_EQ(stack.push("div", "", "a b c d e"), CssExactAncestors::Result::Limit);
  EXPECT_EQ(stack.depth(), 0u);
  const std::string longName(257, 'x');
  ASSERT_EQ(stack.push(longName, longName, longName), CssExactAncestors::Result::Ready);
  EXPECT_TRUE(stack.tag(0).empty());
  EXPECT_TRUE(stack.id(0).empty());
  EXPECT_TRUE(stack.classAt(0, 0).empty());
  for (size_t i = 1; i < CssExactAncestors::MAX_DEPTH; ++i)
    ASSERT_EQ(stack.push("div", "", ""), CssExactAncestors::Result::Ready);
  EXPECT_EQ(stack.push("div", "", ""), CssExactAncestors::Result::Limit);
  EXPECT_EQ(stack.depth(), CssExactAncestors::MAX_DEPTH);
  EXPECT_LE(stack.capacityBytes(), CssExactAncestors::MAX_BYTES);
}

TEST(CssExactAncestors, MaximumDepthAndTokensStayWithinArenaBudget) {
  CssExactAncestors stack;
  const std::string token(CssExactAncestors::MAX_TOKEN, 'x');
  const std::string classes = token + " " + token + " " + token + " " + token;
  for (size_t i = 0; i < CssExactAncestors::MAX_DEPTH; ++i)
    ASSERT_EQ(stack.push(token, token, classes), CssExactAncestors::Result::Ready);
  EXPECT_EQ(stack.usedBytes(), CssExactAncestors::MAX_BYTES);
  EXPECT_EQ(stack.capacityBytes(), CssExactAncestors::MAX_BYTES);
  EXPECT_EQ(stack.tag(0), token);
  EXPECT_EQ(stack.classAt(CssExactAncestors::MAX_DEPTH - 1, 3), token);
  EXPECT_EQ(stack.push("div", "", ""), CssExactAncestors::Result::Limit);
}

TEST(CssExactAncestors, PrepassAllocationFailureDiscardsDiscoveryAndCanRetry) {
  CssParser parser("unused");
  parser.enablePublisherFontCollection();
  std::string css = "@font-face{font-family:A;src:url(a.ttf)} div p{font-family:A}";
  const auto producer = [](void* raw, CssParser::ChunkConsumer consume, void* context) {
    const auto& text = *static_cast<const std::string*>(raw);
    return consume(context, reinterpret_cast<const uint8_t*>(text.data()), text.size());
  };
  ASSERT_EQ(parser.loadFromChunks(producer, &css), CssParser::ParseResult::Complete);
  const std::string html = "<div><p>text</p></div>";
  PublisherFontPrepass failed(parser, false);
  failNextArrayNothrow = true;
  EXPECT_EQ(failed.feed(reinterpret_cast<const uint8_t*>(html.data()), html.size(), true),
            PublisherFontPrepass::Status::Unavailable);
  EXPECT_FALSE(failNextArrayNothrow);
  EXPECT_EQ(failed.families(), 0u);
  EXPECT_EQ(failed.expatLiveBytes(), 0u);
  PublisherFontPrepass retry(parser, false);
  ASSERT_EQ(retry.feed(reinterpret_cast<const uint8_t*>(html.data()), html.size(), true),
            PublisherFontPrepass::Status::Complete);
  EXPECT_NE(retry.families(), 0u);
}
