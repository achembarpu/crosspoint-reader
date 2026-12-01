#include <PublisherFontCache.h>
#include <PublisherFontTable.h>
#include <gtest/gtest.h>

#include <new>
#include <string>
#include <vector>

namespace {
bool failNextArena = false;
bool failNextTable = false;
}  // namespace
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  if (failNextTable) {
    failNextTable = false;
    return nullptr;
  }
  try {
    return ::operator new(size);
  } catch (...) {
    return nullptr;
  }
}
void operator delete(void* ptr, const std::nothrow_t&) noexcept { ::operator delete(ptr); }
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
  EXPECT_EQ(table.base(*table.face(0)), "OPS/a/");
  EXPECT_EQ(table.source(*table.face(0)), "font.ttf");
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

namespace {
struct Buffer {
  std::vector<uint8_t> bytes;
  size_t position = 0;
  size_t operations = 0;
  size_t failAt = static_cast<size_t>(-1);
  static bool write(void* ctx, const uint8_t* data, size_t size) {
    auto& buffer = *static_cast<Buffer*>(ctx);
    if (buffer.operations++ == buffer.failAt) return false;
    buffer.bytes.insert(buffer.bytes.end(), data, data + size);
    return true;
  }
  static bool read(void* ctx, uint8_t* data, size_t size) {
    auto& buffer = *static_cast<Buffer*>(ctx);
    if (buffer.operations++ == buffer.failAt || size > buffer.bytes.size() - buffer.position) return false;
    memcpy(data, buffer.bytes.data() + buffer.position, size);
    buffer.position += size;
    return true;
  }
};
}  // namespace

TEST(PublisherFontCache, RoundTripPreservesExactNamesPathsAndStyles) {
  PublisherFontTable original;
  uint8_t first = 0, second = 0;
  ASSERT_EQ(original.internFamily("hzkvwrsji", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(original.internFamily("vjpflhpsq", second), PublisherFontTable::Result::Ok);
  ASSERT_EQ(original.addFace(first, 0, "OPS/a/", "font.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(original.addFace(second, 3, "OPS/b/", "font.ttf"), PublisherFontTable::Result::Ok);
  Buffer bytes;
  ASSERT_TRUE(publisherFontCache::write(original, Buffer::write, &bytes));
  EXPECT_EQ(bytes.operations, 9u);  // Counts plus a header and payload per entry.
  bytes.operations = 0;
  PublisherFontTable decoded;
  ASSERT_EQ(publisherFontCache::read(Buffer::read, &bytes, decoded), publisherFontCache::Result::Ok);
  EXPECT_EQ(decoded.findFamily("HZKVWRSJI"), first);
  EXPECT_EQ(decoded.findFamily("vjpflhpsq"), second);
  ASSERT_EQ(decoded.faceCount(), 2);
  EXPECT_EQ(decoded.path(*decoded.face(0)), "OPS/a/font.ttf");
  EXPECT_EQ(decoded.base(*decoded.face(0)), "OPS/a/");
  EXPECT_EQ(decoded.source(*decoded.face(0)), "font.ttf");
  EXPECT_EQ(decoded.path(*decoded.face(1)), "OPS/b/font.ttf");
  EXPECT_EQ(decoded.face(1)->style, 3);
}

TEST(PublisherFontCache, ReadFailureOrMalformedInputLeavesPreviousTableUntouched) {
  PublisherFontTable prior;
  uint8_t id = 0;
  ASSERT_EQ(prior.internFamily("prior", id), PublisherFontTable::Result::Ok);
  ASSERT_EQ(prior.addFace(id, 0, {}, "old.ttf"), PublisherFontTable::Result::Ok);
  PublisherFontTable next;
  ASSERT_EQ(next.internFamily("new", id), PublisherFontTable::Result::Ok);
  ASSERT_EQ(next.addFace(id, 2, {}, "new.ttf"), PublisherFontTable::Result::Ok);
  Buffer bytes;
  ASSERT_TRUE(publisherFontCache::write(next, Buffer::write, &bytes));
  const auto good = bytes.bytes;
  for (size_t cut = 0; cut < good.size(); ++cut) {
    bytes.bytes.assign(good.begin(), good.begin() + cut);
    bytes.position = bytes.operations = 0;
    EXPECT_EQ(publisherFontCache::read(Buffer::read, &bytes, prior), publisherFontCache::Result::Unavailable);
    ASSERT_EQ(prior.faceCount(), 1);
    EXPECT_EQ(prior.path(*prior.face(0)), "old.ttf");
  }
  bytes.bytes = good;
  bytes.bytes[2 + 1 + 3] = 0;  // A face cannot reference family zero.
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontCache::read(Buffer::read, &bytes, prior), publisherFontCache::Result::Invalid);
  EXPECT_EQ(prior.path(*prior.face(0)), "old.ttf");
}

TEST(PublisherFontCache, EmptyTableUsesOnlyTwoPayloadBytes) {
  PublisherFontTable empty;
  Buffer bytes;
  ASSERT_TRUE(publisherFontCache::write(empty, Buffer::write, &bytes));
  EXPECT_EQ(bytes.bytes.size(), 2u);
  EXPECT_EQ(bytes.operations, 1u);
  bytes.operations = 0;
  ASSERT_EQ(publisherFontCache::read(Buffer::read, &bytes, empty), publisherFontCache::Result::Ok);
  EXPECT_EQ(bytes.operations, 1u);
  EXPECT_EQ(empty.capacityBytes(), 0u);
}

TEST(PublisherFontCache, AllocationFailurePreservesPreviousTableAndCanRetry) {
  PublisherFontTable oldTable, newTable;
  uint8_t id = 0;
  ASSERT_EQ(oldTable.internFamily("old", id), PublisherFontTable::Result::Ok);
  ASSERT_EQ(newTable.internFamily("new", id), PublisherFontTable::Result::Ok);
  Buffer bytes;
  ASSERT_TRUE(publisherFontCache::write(newTable, Buffer::write, &bytes));
  bytes.operations = 0;
  failNextTable = true;
  EXPECT_EQ(publisherFontCache::read(Buffer::read, &bytes, oldTable), publisherFontCache::Result::OutOfMemory);
  EXPECT_EQ(oldTable.findFamily("old"), 1);
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontCache::read(Buffer::read, &bytes, oldTable), publisherFontCache::Result::Ok);
  EXPECT_EQ(oldTable.findFamily("new"), 1);
}

TEST(PublisherFontCache, AnyWriteFailureIsReportedAndCanRetry) {
  PublisherFontTable table;
  uint8_t id = 0;
  ASSERT_EQ(table.internFamily("Family", id), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(id, 0, {}, "font.ttf"), PublisherFontTable::Result::Ok);
  Buffer complete;
  ASSERT_TRUE(publisherFontCache::write(table, Buffer::write, &complete));
  for (size_t fail = 0; fail < complete.operations; ++fail) {
    Buffer interrupted;
    interrupted.failAt = fail;
    EXPECT_FALSE(publisherFontCache::write(table, Buffer::write, &interrupted));
    EXPECT_EQ(table.findFamily("family"), 1);
    EXPECT_EQ(table.path(*table.face(0)), "font.ttf");
  }
  Buffer retry;
  ASSERT_TRUE(publisherFontCache::write(table, Buffer::write, &retry));
  EXPECT_EQ(retry.bytes, complete.bytes);
}

TEST(PublisherFontTable, FaceRecordAllocationFailurePreservesNamesAndCanRetry) {
  PublisherFontTable table;
  uint8_t id = 0;
  ASSERT_EQ(table.internFamily("Family", id), PublisherFontTable::Result::Ok);
  const auto used = table.usedBytes();
  failNextArena = true;
  EXPECT_EQ(table.addFace(id, 0, {}, "font.ttf"), PublisherFontTable::Result::OutOfMemory);
  EXPECT_EQ(table.faceCount(), 0);
  EXPECT_EQ(table.usedBytes(), used);
  EXPECT_EQ(table.findFamily("family"), id);
  EXPECT_EQ(table.addFace(id, 0, {}, "font.ttf"), PublisherFontTable::Result::Ok);
}

TEST(PublisherFontCache, RoundTripKeepsLiteralBaseSeparateFromRawUrl) {
  PublisherFontTable table;
  uint8_t id = 0;
  ASSERT_EQ(table.internFamily("Family", id), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(id, 0, "OPS/css%20raw/", "font%20one.ttf"), PublisherFontTable::Result::Ok);
  Buffer bytes;
  ASSERT_TRUE(publisherFontCache::write(table, Buffer::write, &bytes));
  bytes.operations = 0;
  PublisherFontTable decoded;
  ASSERT_EQ(publisherFontCache::read(Buffer::read, &bytes, decoded), publisherFontCache::Result::Ok);
  ASSERT_EQ(decoded.faceCount(), 1);
  EXPECT_EQ(decoded.base(*decoded.face(0)), "OPS/css%20raw/");
  EXPECT_EQ(decoded.source(*decoded.face(0)), "font%20one.ttf");
  bytes.position = bytes.operations = 0;
  const size_t faceHeader = 2 + 1 + std::string_view("Family").size();
  bytes.bytes[faceHeader + 2] = bytes.bytes[faceHeader + 3];
  EXPECT_EQ(publisherFontCache::read(Buffer::read, &bytes, decoded), publisherFontCache::Result::Invalid);
  EXPECT_EQ(decoded.base(*decoded.face(0)), "OPS/css%20raw/");
}
