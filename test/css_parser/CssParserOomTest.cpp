#include <gtest/gtest.h>
#include <new>

#include "CssParser.h"

namespace { bool failNextNothrow = false; }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  if (failNextNothrow) { failNextNothrow = false; return nullptr; }
  try { return ::operator new(size); } catch (...) { return nullptr; }
}
void operator delete(void* ptr, const std::nothrow_t&) noexcept { ::operator delete(ptr); }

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
