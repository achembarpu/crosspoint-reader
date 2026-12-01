#include <PublisherFontTable.h>
#include <gtest/gtest.h>

#include <new>
#include <string>

namespace {
bool failNextArena = false;
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  if (failNextArena) {
    failNextArena = false;
    return nullptr;
  }
  try {
    return ::operator new[](size);
  } catch (...) {
    return nullptr;
  }
}
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { ::operator delete[](ptr); }

TEST(PublisherFontTable, ExactNamesSeparateFormerHashCollision) {
  PublisherFontTable table;
  uint8_t first = 0, second = 0, same = 0;
  EXPECT_EQ(table.capacityBytes(), 0u);
  ASSERT_EQ(table.internFamily("hzkvwrsji", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("vjpflhpsq", second), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("HZKVWRSJI", same), PublisherFontTable::Result::Ok);
  EXPECT_NE(first, second);
  EXPECT_EQ(first, same);
  EXPECT_EQ(table.family(first), "hzkvwrsji");
  ASSERT_EQ(table.addFace(first, 0, "OPS/a/", "font.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(second, 3, "OPS/b/", "font.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_NE(table.face(0), nullptr);
  ASSERT_NE(table.face(1), nullptr);
  EXPECT_EQ(table.path(*table.face(0)), "OPS/a/font.ttf");
  EXPECT_EQ(table.path(*table.face(1)), "OPS/b/font.ttf");
  EXPECT_EQ(table.face(1)->style, 3);
}

TEST(PublisherFontTable, LimitsAndInvalidInputPreserveExistingEntries) {
  PublisherFontTable table;
  uint8_t id = 0;
  ASSERT_EQ(table.internFamily("Original", id), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(id, 0, {}, "font.ttf"), PublisherFontTable::Result::Ok);
  const auto used = table.usedBytes();
  EXPECT_EQ(table.addFace(id, 0, std::string(255, 'a'), "x"), PublisherFontTable::Result::Limit);
  EXPECT_EQ(table.addFace(id, 4, {}, "x"), PublisherFontTable::Result::Invalid);
  EXPECT_EQ(table.addFace(0, 0, {}, "x"), PublisherFontTable::Result::Invalid);
  EXPECT_EQ(table.usedBytes(), used);
  EXPECT_EQ(table.path(*table.face(0)), "font.ttf");
  for (size_t i = 1; i < PublisherFontTable::MAX_FACES; ++i)
    ASSERT_EQ(table.addFace(id, static_cast<uint8_t>(i % 4), {}, "x"), PublisherFontTable::Result::Ok);
  EXPECT_EQ(table.addFace(id, 0, {}, "x"), PublisherFontTable::Result::Limit);
  EXPECT_EQ(table.faceCount(), PublisherFontTable::MAX_FACES);
}

TEST(PublisherFontTable, AllocationFailurePreservesEntriesAndCanRetry) {
  PublisherFontTable table;
  uint8_t id = 0;
  ASSERT_EQ(table.internFamily("Original", id), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(id, 0, {}, "old.ttf"), PublisherFontTable::Result::Ok);
  const auto used = table.usedBytes();
  const std::string longPath(80, 'x');
  failNextArena = true;
  EXPECT_EQ(table.addFace(id, 1, {}, longPath), PublisherFontTable::Result::OutOfMemory);
  EXPECT_FALSE(failNextArena);
  EXPECT_EQ(table.usedBytes(), used);
  ASSERT_EQ(table.faceCount(), 1);
  EXPECT_EQ(table.path(*table.face(0)), "old.ttf");
  EXPECT_EQ(table.addFace(id, 1, {}, longPath), PublisherFontTable::Result::Ok);
  EXPECT_EQ(table.path(*table.face(1)), longPath);
}

TEST(PublisherFontTable, FamilyAndTotalByteLimitsAreCheckedBeforeMutation) {
  PublisherFontTable families;
  uint8_t id = 0;
  for (size_t i = 0; i < PublisherFontTable::MAX_FAMILIES; ++i)
    ASSERT_EQ(families.internFamily("family-" + std::to_string(i), id), PublisherFontTable::Result::Ok);
  EXPECT_EQ(families.internFamily("overflow", id), PublisherFontTable::Result::Limit);
  EXPECT_EQ(families.familyCount(), PublisherFontTable::MAX_FAMILIES);
  EXPECT_EQ(families.findFamily("FAMILY-0"), 1);

  PublisherFontTable bytes;
  bool limitReached = false;
  for (size_t i = 0; i < PublisherFontTable::MAX_FAMILIES; ++i) {
    const std::string name = std::string(250, 'a') + std::to_string(i);
    const auto oldUsed = bytes.usedBytes();
    const auto result = bytes.internFamily(name, id);
    if (result == PublisherFontTable::Result::Limit) {
      EXPECT_EQ(bytes.usedBytes(), oldUsed);
      EXPECT_NE(bytes.findFamily(std::string(250, 'a') + "0"), 0);
      limitReached = true;
      break;
    }
    ASSERT_EQ(result, PublisherFontTable::Result::Ok);
  }
  EXPECT_TRUE(limitReached);
  EXPECT_LE(bytes.capacityBytes(), PublisherFontTable::MAX_BYTES);
}
