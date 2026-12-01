#include <gtest/gtest.h>
#include <new>

#include "CssParser.h"
#include "PublisherFontSources.h"

namespace { bool failNextNothrow = false; bool failNextArrayNothrow = false; }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  if (failNextNothrow) { failNextNothrow = false; return nullptr; }
  try { return ::operator new(size); } catch (...) { return nullptr; }
}
void operator delete(void* ptr, const std::nothrow_t&) noexcept { ::operator delete(ptr); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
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
