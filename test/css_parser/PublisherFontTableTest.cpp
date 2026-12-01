#include <PublisherFontCache.h>
#include <PublisherFontManifest.h>
#include <PublisherFontIdentity.h>
#include <PublisherFontSelection.h>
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
  bytes.bytes[3 + 1 + 3] = 0;  // A face cannot reference family zero.
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontCache::read(Buffer::read, &bytes, prior), publisherFontCache::Result::Invalid);
  EXPECT_EQ(prior.path(*prior.face(0)), "old.ttf");
}

TEST(PublisherFontCache, EmptyTableUsesOnlyTwoPayloadBytes) {
  PublisherFontTable empty;
  Buffer bytes;
  ASSERT_TRUE(publisherFontCache::write(empty, Buffer::write, &bytes));
  EXPECT_EQ(bytes.bytes.size(), 3u);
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
  const size_t faceHeader = 3 + 1 + std::string_view("Family").size();
  bytes.bytes[faceHeader + 2] = bytes.bytes[faceHeader + 3];
  EXPECT_EQ(publisherFontCache::read(Buffer::read, &bytes, decoded), publisherFontCache::Result::Invalid);
  EXPECT_EQ(decoded.base(*decoded.face(0)), "OPS/css%20raw/");
}

TEST(PublisherFontTable, NonAsciiCaseVariantsRemainDistinctWithoutUnicodeCaseFold) {
  PublisherFontTable table;
  uint8_t first = 0, second = 0;
  ASSERT_EQ(table.internFamily("École", first), PublisherFontTable::Result::Ok);
  EXPECT_EQ(table.findFamily("école"), 0);
  ASSERT_EQ(table.internFamily("école", second), PublisherFontTable::Result::Ok);
  EXPECT_NE(first, second);
  EXPECT_EQ(table.findFamily("ÉCOLE"), first);  // ASCII letters still fold.
}

TEST(PublisherFontTable, FamilyChoicesRespectOrderAndGenericFallback) {
  PublisherFontTable table;
  uint8_t missing = 0, first = 0, second = 0, choice = 0;
  ASSERT_EQ(table.internFamily("Missing", missing), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("First", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("Second", second), PublisherFontTable::Result::Ok);
  const uint8_t choices[] = {missing, first, second, 0};
  ASSERT_EQ(table.internChoice(choices, 4, choice), PublisherFontTable::Result::Ok);
  EXPECT_EQ(table.selectChoice(choice), 0);
  ASSERT_EQ(table.addFace(second, 0, {}, "second.ttf"), PublisherFontTable::Result::Ok);
  EXPECT_EQ(table.selectChoice(choice), second);
  ASSERT_EQ(table.addFace(first, 0, {}, "first.ttf"), PublisherFontTable::Result::Ok);
  EXPECT_EQ(table.selectChoice(choice), first);
  const uint8_t stopped[] = {missing, 0};
  ASSERT_EQ(table.internChoice(stopped, 2, choice), PublisherFontTable::Result::Ok);
  EXPECT_EQ(table.selectChoice(choice), 0);
}

TEST(PublisherFontTable, FamilyChoiceAllocationFailureCanRetryWithoutChangingEntries) {
  PublisherFontTable table;
  uint8_t first = 0, second = 0, choice = 0;
  ASSERT_EQ(table.internFamily("First", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("Second", second), PublisherFontTable::Result::Ok);
  const uint8_t families[] = {first, second};
  failNextArena = true;
  EXPECT_EQ(table.internChoice(families, 2, choice), PublisherFontTable::Result::OutOfMemory);
  EXPECT_EQ(table.choiceCount(), 0);
  EXPECT_EQ(table.findFamily("first"), first);
  ASSERT_EQ(table.internChoice(families, 2, choice), PublisherFontTable::Result::Ok);
  EXPECT_EQ(choice, 1);
}

TEST(PublisherFontCache, OrderedChoicesSurviveCacheRoundTrip) {
  PublisherFontTable table;
  uint8_t first = 0, second = 0, choice = 0;
  ASSERT_EQ(table.internFamily("First", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("Second", second), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(first, 0, {}, "missing.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(second, 0, {}, "available.ttf"), PublisherFontTable::Result::Ok);
  const uint8_t alternatives[] = {first, second};
  ASSERT_EQ(table.internChoice(alternatives, 2, choice), PublisherFontTable::Result::Ok);
  Buffer bytes;
  ASSERT_TRUE(publisherFontCache::write(table, Buffer::write, &bytes));
  bytes.operations = 0;
  PublisherFontTable decoded;
  ASSERT_EQ(publisherFontCache::read(Buffer::read, &bytes, decoded), publisherFontCache::Result::Ok);
  EXPECT_EQ(decoded.choiceSize(choice), 2);
  EXPECT_EQ(decoded.choiceFamily(choice, 0), first);
  EXPECT_EQ(decoded.choiceFamily(choice, 1), second);
}

TEST(PublisherFontSelection, FallsBackOnlyAfterConfirmedMissingOrUnsupportedSources) {
  PublisherFontTable table;
  uint8_t first = 0, second = 0, choice = 0;
  ASSERT_EQ(table.internFamily("First", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("Second", second), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(first, 0, {}, "missing.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(second, 0, {}, "valid.ttf"), PublisherFontTable::Result::Ok);
  const uint8_t candidates[] = {first, second};
  ASSERT_EQ(table.internChoice(candidates, 2, choice), PublisherFontTable::Result::Ok);
  for (auto skipped : {publisherFontSelection::Attempt::Missing, publisherFontSelection::Attempt::Unsupported}) {
    unsigned attempts = 0;
    const auto selected = publisherFontSelection::select(table, 0, choice, [&](uint8_t id) {
      ++attempts;
      return id == first ? skipped : publisherFontSelection::Attempt::Ready;
    });
    EXPECT_EQ(selected.status, publisherFontSelection::Status::Selected);
    EXPECT_EQ(selected.family, second);
    EXPECT_EQ(attempts, 2u);
  }
  unsigned attempts = 0;
  const auto unavailable = publisherFontSelection::select(table, 0, choice, [&](uint8_t) {
    ++attempts;
    return publisherFontSelection::Attempt::Unavailable;
  });
  EXPECT_EQ(unavailable.status, publisherFontSelection::Status::Unavailable);
  EXPECT_EQ(attempts, 1u);
}

TEST(PublisherFontSelection, GenericStopsTheListAndInvalidReferencesFail) {
  PublisherFontTable table;
  uint8_t first = 0, second = 0, choice = 0;
  ASSERT_EQ(table.internFamily("First", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("Second", second), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(first, 0, {}, "first.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(second, 0, {}, "second.ttf"), PublisherFontTable::Result::Ok);
  const uint8_t candidates[] = {first, 0};
  ASSERT_EQ(table.internChoice(candidates, 2, choice), PublisherFontTable::Result::Ok);
  unsigned attempts = 0;
  const auto result = publisherFontSelection::select(table, 0, choice, [&](uint8_t id) {
    EXPECT_EQ(id, first);
    ++attempts;
    return publisherFontSelection::Attempt::Missing;
  });
  EXPECT_EQ(result.status, publisherFontSelection::Status::ReaderDefault);
  EXPECT_EQ(attempts, 1u);
  EXPECT_EQ(publisherFontSelection::select(table, 0, 63, [](uint8_t) { return publisherFontSelection::Attempt::Ready; })
                .status,
            publisherFontSelection::Status::Invalid);
}

TEST(PublisherFontSelection, NumericWeightsChooseNearestAvailableFaceInCssOrder) {
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("Family", family), PublisherFontTable::Result::Ok);
  for (const auto weight : {100, 400, 500, 600, 700, 800, 900}) {
    ASSERT_EQ(table.addFace(family, weight >= 700 ? 1 : 0, {}, "upright.ttf", weight), PublisherFontTable::Result::Ok);
    ASSERT_EQ(table.addFace(family, weight >= 700 ? 3 : 2, {}, "italic.ttf", weight), PublisherFontTable::Result::Ok);
  }
  for (const auto style : {0, 1, 2, 3}) {
    const auto selected = publisherFontSelection::selectFace(table, family, style, [](uint8_t) {
      return publisherFontSelection::Attempt::Ready;
    });
    ASSERT_EQ(selected.status, publisherFontSelection::Status::Selected);
    EXPECT_EQ(table.face(selected.face)->weight, (style & 1) ? 700 : 400);
    EXPECT_EQ(table.face(selected.face)->style & 2, style & 2);
  }
  std::vector<uint16_t> attempts;
  const auto fallback = publisherFontSelection::selectFace(table, family, 0, [&](uint8_t index) {
    attempts.push_back(table.face(index)->weight);
    return attempts.size() == 3 ? publisherFontSelection::Attempt::Ready : publisherFontSelection::Attempt::Missing;
  });
  EXPECT_EQ(fallback.status, publisherFontSelection::Status::Selected);
  EXPECT_EQ(attempts, (std::vector<uint16_t>{400, 500, 100}));
  attempts.clear();
  const auto interrupted = publisherFontSelection::selectFace(table, family, 1, [&](uint8_t index) {
    attempts.push_back(table.face(index)->weight);
    return publisherFontSelection::Attempt::Unavailable;
  });
  EXPECT_EQ(interrupted.status, publisherFontSelection::Status::Unavailable);
  EXPECT_EQ(attempts, (std::vector<uint16_t>{700}));
}

TEST(PublisherFontSelection, BoldMatchingPrefersHeavierThenLighterAndPreferredSlant) {
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("Family", family), PublisherFontTable::Result::Ok);
  for (uint16_t weight : {100, 600, 800, 900}) {
    ASSERT_EQ(table.addFace(family, weight >= 700 ? 1 : 0, {}, "upright.ttf", weight), PublisherFontTable::Result::Ok);
  }
  ASSERT_EQ(table.addFace(family, 3, {}, "exact-italic.ttf", 700), PublisherFontTable::Result::Ok);
  std::vector<uint16_t> attempted;
  const auto selected = publisherFontSelection::selectFace(table, family, 1, [&](uint8_t index) {
    attempted.push_back(table.face(index)->weight);
    return attempted.size() < 3 ? publisherFontSelection::Attempt::Unsupported : publisherFontSelection::Attempt::Ready;
  });
  EXPECT_EQ(selected.status, publisherFontSelection::Status::Selected);
  EXPECT_EQ(attempted, (std::vector<uint16_t>{800, 900, 600}));
}

TEST(PublisherFontCache, InvalidNumericWeightDoesNotReplacePreviousTable) {
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("F", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "f.ttf", 400), PublisherFontTable::Result::Ok);
  Buffer bytes;
  ASSERT_TRUE(publisherFontCache::write(table, Buffer::write, &bytes));
  const size_t weight = 3 + 1 + 1 + 4;  // Counts, name, and first four face-header bytes.
  bytes.bytes[weight] = bytes.bytes[weight + 1] = 0;
  EXPECT_EQ(publisherFontCache::read(Buffer::read, &bytes, table), publisherFontCache::Result::Invalid);
  ASSERT_EQ(table.faceCount(), 1);
  EXPECT_EQ(table.face(0)->weight, 400);
}

namespace {
struct ManifestResolver {
  std::array<publisherFontManifest::Entry, 4> expected{};
  size_t calls = 0;
  size_t unavailableAt = SIZE_MAX;
  size_t changeAt = SIZE_MAX;
  static publisherFontManifest::ResolveResult resolve(void* raw, uint8_t family, uint8_t style, uint8_t& face,
                                                        publisherFontManifest::Digest& digest) {
    auto& self = *static_cast<ManifestResolver*>(raw);
    const auto call = self.calls++;
    if (call == self.unavailableAt) return publisherFontManifest::ResolveResult::Unavailable;
    for (const auto& entry : self.expected) {
      if (entry.family == family && entry.style == style) {
        face = entry.face;
        digest = entry.digest;
        if (call == self.changeAt) face = face == publisherFontManifest::NO_FACE ? 0 : (face + 1) % 32;
        return publisherFontManifest::ResolveResult::Available;
      }
    }
    return publisherFontManifest::ResolveResult::Unavailable;
  }
};
}

TEST(PublisherFontManifest, OrderedOutcomesDetectChangedFallbackAndExactSource) {
  using namespace publisherFontManifest;
  Entry regular{1, 0, 7, {}}, bold{1, 1, NO_FACE, {}};
  regular.digest[0] = 0x42;
  Collector manifest;
  ASSERT_TRUE(manifest.record(bold));
  ASSERT_TRUE(manifest.record(regular));
  EXPECT_EQ(manifest[0].style, 0);
  EXPECT_EQ(manifest[1].style, 1);
  EXPECT_TRUE(manifest.record(regular));
  ManifestResolver resolver;
  resolver.expected[0] = regular;
  resolver.expected[1] = bold;
  Buffer bytes;
  ASSERT_EQ(writeVerified(manifest, ManifestResolver::resolve, &resolver, Buffer::write, &bytes), Result::Valid);
  EXPECT_EQ(resolver.calls, 4u);  // Rechecked after the write.
  resolver.calls = 0;
  ASSERT_EQ(validate(Buffer::read, &bytes, bytes.bytes.size(), ManifestResolver::resolve, &resolver), Result::Valid);
  bytes.position = bytes.operations = 0;
  resolver.calls = 0;
  resolver.changeAt = 0;  // A formerly missing earlier face becomes the selected source.
  EXPECT_EQ(validate(Buffer::read, &bytes, bytes.bytes.size(), ManifestResolver::resolve, &resolver), Result::Changed);
  bytes.position = bytes.operations = 0;
  resolver.calls = 0;
  resolver.changeAt = SIZE_MAX;
  resolver.expected[0].digest[31] ^= 1;  // Same face index, different source bytes.
  EXPECT_EQ(validate(Buffer::read, &bytes, bytes.bytes.size(), ManifestResolver::resolve, &resolver), Result::Changed);
  bytes.position = bytes.operations = 0;
  resolver.calls = 0;
  resolver.expected[0] = regular;
  resolver.expected[1].face = 3;  // Previously no usable face, now one exists.
  EXPECT_EQ(validate(Buffer::read, &bytes, bytes.bytes.size(), ManifestResolver::resolve, &resolver), Result::Changed);
}

TEST(PublisherFontManifest, LaterReadFailureOrInvalidRecordOverridesEarlierChange) {
  using namespace publisherFontManifest;
  Entry first{1, 0, 1, {}}, second{1, 1, 2, {}};
  Collector manifest;
  ASSERT_TRUE(manifest.record(first)); ASSERT_TRUE(manifest.record(second));
  ManifestResolver resolver;
  resolver.expected[0] = first; resolver.expected[1] = second;
  Buffer bytes;
  ASSERT_EQ(writeVerified(manifest, ManifestResolver::resolve, &resolver, Buffer::write, &bytes), Result::Valid);
  const size_t fullLength = bytes.bytes.size();
  bytes.bytes.pop_back(); bytes.position = bytes.operations = 0;
  resolver.calls = 0; resolver.changeAt = 0;
  EXPECT_EQ(validate(Buffer::read, &bytes, fullLength, ManifestResolver::resolve, &resolver), Result::Unavailable);
  bytes.bytes.push_back(0); bytes.position = bytes.operations = 0;
  bytes.bytes[HEADER_BYTES + ENTRY_BYTES + 1] = 9;  // Invalid style in the second record.
  resolver.calls = 0;
  EXPECT_EQ(validate(Buffer::read, &bytes, fullLength, ManifestResolver::resolve, &resolver), Result::Invalid);
}

TEST(PublisherFontManifest, FailedWriteOrChangedSecondVerificationCannotPublish) {
  using namespace publisherFontManifest;
  Entry entry{1, 0, 1, {}};
  Collector manifest;
  ASSERT_TRUE(manifest.record(entry));
  ManifestResolver resolver;
  resolver.expected[0] = entry;
  Buffer bytes;
  bytes.failAt = 1;
  EXPECT_EQ(writeVerified(manifest, ManifestResolver::resolve, &resolver, Buffer::write, &bytes), Result::Unavailable);
  bytes = {};
  resolver.calls = 0; resolver.changeAt = 1;
  EXPECT_EQ(writeVerified(manifest, ManifestResolver::resolve, &resolver, Buffer::write, &bytes), Result::Changed);
}

TEST(PublisherFontManifest, AllocationOrConflictingOutcomePoisonsCollector) {
  using namespace publisherFontManifest;
  Collector allocation;
  Entry entry{1, 0, 1, {}};
  failNextArena = true;
  EXPECT_FALSE(allocation.record(entry));
  EXPECT_TRUE(allocation.failed());
  EXPECT_FALSE(allocation.record(entry));
  Collector conflicting;
  ASSERT_TRUE(conflicting.record(entry));
  entry.face = 2;
  EXPECT_FALSE(conflicting.record(entry));
  EXPECT_TRUE(conflicting.failed());
  Entry noFace{1, 1, NO_FACE, {}};
  noFace.digest[0] = 1;
  EXPECT_FALSE(valid(noFace));
}

TEST(PublisherFontManifest, BoundedSortedEntriesAndUnavailableTakePrecedenceOverChange) {
  using namespace publisherFontManifest;
  Collector manifest;
  for (uint8_t family = 1; family <= PublisherFontTable::MAX_FACES; ++family)
    for (uint8_t style = 0; style < 4; ++style)
      ASSERT_TRUE(manifest.record({family, style, NO_FACE, {}}));
  EXPECT_EQ(manifest.size(), MAX_ENTRIES);
  EXPECT_FALSE(manifest.record({static_cast<uint8_t>(PublisherFontTable::MAX_FACES + 1), 0, NO_FACE, {}}));
  EXPECT_TRUE(manifest.failed());

  Collector two;
  ASSERT_TRUE(two.record({1, 0, NO_FACE, {}}));
  ASSERT_TRUE(two.record({1, 1, NO_FACE, {}}));
  ManifestResolver resolver;
  resolver.expected[0] = {1, 0, NO_FACE, {}};
  resolver.expected[1] = {1, 1, NO_FACE, {}};
  resolver.changeAt = 0;
  resolver.unavailableAt = 1;
  EXPECT_EQ(two.verify(ManifestResolver::resolve, &resolver), Result::Unavailable);
}

TEST(PublisherFontIdentity, FutureEnvelopeFailsClosedAndRecoveryNeverResolvesSources) {
  using namespace publisherFontManifest;
  const Entry entry{1, 0, 3, {}};
  Collector manifest;
  ASSERT_TRUE(manifest.record(entry));
  ManifestResolver resolver;
  resolver.expected[0] = entry;
  Buffer bytes;
  ASSERT_EQ(publisherFontIdentity::writeVerified(manifest, ManifestResolver::resolve, &resolver, Buffer::write, &bytes),
            Result::Valid);
  const auto size = bytes.bytes.size();
  resolver.calls = 0;
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontIdentity::inspectForRecovery(Buffer::read, &bytes, size), Result::Valid);
  EXPECT_EQ(resolver.calls, 0u);
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontIdentity::validate(Buffer::read, &bytes, size, nullptr, nullptr), Result::Unavailable);
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontIdentity::validate(Buffer::read, &bytes, size, ManifestResolver::resolve, &resolver),
            Result::Valid);
  bytes.position = bytes.operations = 0;
  bytes.bytes[1] = 2;  // A future identity type is preserved, not interpreted.
  EXPECT_EQ(publisherFontIdentity::validate(Buffer::read, &bytes, size, ManifestResolver::resolve, &resolver),
            Result::Unavailable);
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontIdentity::inspectForRecovery(Buffer::read, &bytes, size), Result::Unavailable);
  bytes.bytes[1] = publisherFontIdentity::PUBLISHER;
  bytes.bytes[publisherFontIdentity::HEADER_BYTES] = VERSION + 1;  // Future publisher manifest version.
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontIdentity::validate(Buffer::read, &bytes, size, ManifestResolver::resolve, &resolver),
            Result::Unavailable);
  bytes.position = bytes.operations = 0;
  EXPECT_EQ(publisherFontIdentity::inspectForRecovery(Buffer::read, &bytes, size), Result::Unavailable);
}

TEST(PublisherFontIdentity, ColdPlanKeepsPerFamilyStylesAndNeverPublishesPartialInput) {
  using namespace publisherFontManifest;
  Collector manifest;
  const Entry a{1, 0, 0, {}}, b{1, 2, 1, {}}, c{3, 1, NO_FACE, {}};
  ASSERT_TRUE(manifest.record(a)); ASSERT_TRUE(manifest.record(b)); ASSERT_TRUE(manifest.record(c));
  ManifestResolver resolver;
  resolver.expected[0] = a; resolver.expected[1] = b; resolver.expected[2] = c;
  Buffer bytes;
  ASSERT_EQ(publisherFontIdentity::writeVerified(manifest, ManifestResolver::resolve, &resolver, Buffer::write, &bytes),
            Result::Valid);
  const size_t size = bytes.bytes.size();
  Plan plan;
  bytes.position = bytes.operations = 0;
  ASSERT_EQ(publisherFontIdentity::readPlan(Buffer::read, &bytes, size, plan), Result::Valid);
  EXPECT_EQ(plan.families, 0x5u);
  EXPECT_EQ(plan.styles[0], 0x5);
  EXPECT_EQ(plan.styles[1], 0);
  EXPECT_EQ(plan.styles[2], 0x2);
  Plan sentinel;
  ASSERT_TRUE(sentinel.add(64, 3));
  const auto before = sentinel;
  bytes.position = bytes.operations = 0;
  bytes.bytes.pop_back();
  EXPECT_EQ(publisherFontIdentity::readPlan(Buffer::read, &bytes, size, sentinel), Result::Unavailable);
  EXPECT_EQ(sentinel.families, before.families);
  EXPECT_EQ(sentinel.styles, before.styles);
  bytes.bytes.push_back(0);
  bytes.position = bytes.operations = 0;
  bytes.bytes[publisherFontIdentity::HEADER_BYTES + HEADER_BYTES + ENTRY_BYTES + 1] = 9;
  EXPECT_EQ(publisherFontIdentity::readPlan(Buffer::read, &bytes, size, sentinel), Result::Invalid);
  EXPECT_EQ(sentinel.families, before.families);
  EXPECT_EQ(sentinel.styles, before.styles);
}
