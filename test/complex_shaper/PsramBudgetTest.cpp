#include <esp_heap_caps.h>
#include <gtest/gtest.h>

#include "ComplexShaper.h"

TEST(ShaperPsramBudget, RefusesExhaustionAndPreservesInternalReserve) {
  ComplexShaper::releaseAll();
  ComplexShaper::setMemoryBudget(4096);
  fakeHeap::internalFree = 128 * 1024;
  fakeHeap::psramAvailable = true;
  fakeHeap::wrongCapabilities = fakeHeap::allocations = 0;
  void* first = ComplexShaper::allocate(1024);
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(fakeHeap::wrongCapabilities, 0u);
  EXPECT_EQ(ComplexShaper::allocate(4096), nullptr);
  fakeHeap::psramAvailable = false;
  EXPECT_EQ(ComplexShaper::allocate(256), nullptr);
  EXPECT_EQ(fakeHeap::wrongCapabilities, 0u);
  fakeHeap::psramAvailable = true;
  fakeHeap::internalFree = 20 * 1024 - 1;
  const unsigned before = fakeHeap::allocations;
  EXPECT_EQ(ComplexShaper::allocate(256), nullptr);
  EXPECT_EQ(fakeHeap::allocations, before);
  ComplexShaper::deallocate(first);
  EXPECT_EQ(ComplexShaper::memoryStats().current, 0u);
  fakeHeap::internalFree = 128 * 1024;
}

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
std::vector<uint8_t> layout;
bool loadBorrowed(void*, ComplexShaper::Blob* out) {
  *out = {layout.data(), static_cast<uint32_t>(layout.size()), [](void*) {}};
  return true;
}
}  // namespace

namespace {
bool shapeToString(ComplexShaper& shaper, const char* input, std::string& out) {
  TextBuffer buffer;
  if (!shaper.shape(input, buffer)) return false;
  out.assign(buffer.data(), buffer.size());
  return true;
}
}  // namespace

TEST(ShaperPsramBudget, RefusedRunBufferDoesNotAbortAndCanRetry) {
  std::ifstream file(std::string(SHAPING_FIXTURE_DIR) + "/NotoSansBengali-Regular.layout", std::ios::binary);
  layout.assign(std::istreambuf_iterator<char>(file), {});
  ASSERT_FALSE(layout.empty());
  ComplexShaper::releaseAll();
  ComplexShaper::setMemoryBudget(4 * 1024 * 1024);
  fakeHeap::internalFree = 128 * 1024;
  fakeHeap::psramAvailable = true;
  ComplexShaper shaper;
  shaper.setBlobSource(loadBorrowed, nullptr, 12345);
  shaper.setScale(2133);
  std::string result;
  ASSERT_TRUE(shapeToString(shaper, "\xE0\xA6\x95", result));
  ComplexShaper::releaseCache();
  std::string longRun;
  for (int i = 0; i < 80; ++i) longRun += "\xE0\xA6\x95";
  fakeHeap::psramAvailable = false;
  EXPECT_FALSE(shapeToString(shaper, longRun.c_str(), result));
  fakeHeap::psramAvailable = true;
  EXPECT_TRUE(shapeToString(shaper, longRun.c_str(), result));
  ComplexShaper::releaseAll();
}

TEST(ShaperPsramBudget, OutputGrowthFailureDoesNotAbortAndCanRetry) {
  std::ifstream file(std::string(SHAPING_FIXTURE_DIR) + "/NotoSansBengali-Regular.layout", std::ios::binary);
  layout.assign(std::istreambuf_iterator<char>(file), {});
  ASSERT_FALSE(layout.empty());
  ComplexShaper::releaseAll();
  ComplexShaper::setMemoryBudget(4 * 1024 * 1024);
  fakeHeap::internalFree = 128 * 1024;
  fakeHeap::psramAvailable = true;
  fakeHeap::failAt = -1;
  ComplexShaper shaper;
  shaper.setBlobSource(loadBorrowed, nullptr, 12346);
  shaper.setScale(2133);
  const char* word = "\xE0\xA6\x95";
  std::string expected;
  ASSERT_TRUE(shapeToString(shaper, word, expected));
  ComplexShaper::releaseCache();
  TextBuffer output(&ComplexShaper::reallocate, &ComplexShaper::deallocate, ComplexShaper::MAX_OUTPUT_BYTES);
  ASSERT_TRUE(output.reserve(6));  // first token fits; the second must grow
  ComplexShaper::beginMemo();
  fakeHeap::failAt = static_cast<int>(fakeHeap::allocations) + 1;
  EXPECT_FALSE(shaper.shape(word, output));
  EXPECT_FALSE(output.ok());
  EXPECT_TRUE(ComplexShaper::layoutFailed());
  ComplexShaper::endMemo();
  EXPECT_FALSE(ComplexShaper::layoutFailed());
  fakeHeap::failAt = -1;
  ASSERT_TRUE(shaper.shape(word, output));
  EXPECT_EQ(std::string(output.data(), output.size()), expected);
}
