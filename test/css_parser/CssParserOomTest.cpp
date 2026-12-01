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
