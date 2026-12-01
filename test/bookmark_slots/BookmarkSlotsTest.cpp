#include <gtest/gtest.h>
#include <HalStorage.h>
#include <esp_rom_crc.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "BookmarkSlots.h"
namespace fs = std::filesystem;

namespace {
class BookmarkSlotsTest : public ::testing::Test {
 protected:
  fs::path directory;
  std::string base;
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    directory = fs::temp_directory_path() / "crosspoint_bookmark_slots_test" / info->name();
    fs::remove_all(directory);
    fs::create_directories(directory);
    base = (directory / "book.json").string();
    BookmarkSlotTest::legacyRoot = (directory / "legacy").string();
    BookmarkSlotTest::writesBeforeFailure = -1;
    BookmarkSlotTest::shortWriteAfter = -1;
    BookmarkSlotTest::failNextSync = false;
    BookmarkSlotTest::syncsBeforeFailure = -1;
  }
  void TearDown() override { BookmarkSlotTest::legacyRoot.clear(); fs::remove_all(directory); }
  static std::string contents(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }
  static bool writePayload(void* context, HalFile& file, uint32_t& crc) {
    const auto& value = *static_cast<const std::string*>(context);
    if (file.write(value.data(), value.size()) != value.size()) return false;
    crc = esp_rom_crc32_le(crc, reinterpret_cast<const uint8_t*>(value.data()), value.size());
    return true;
  }
  bool write(const std::string& value) {
    return bookmarkSlots::write(base, "/books/book.epub", value.size(), writePayload, const_cast<std::string*>(&value));
  }
  std::string load() {
    HalFile file;
    size_t size = 0;
    EXPECT_EQ(bookmarkSlots::open(base, "/books/book.epub", file, size), bookmarkSlots::ReadResult::Loaded);
    std::string data(size, '\0');
    if (file) { EXPECT_EQ(file.read(data.data(), size), static_cast<int>(size)); EXPECT_TRUE(file.close()); }
    return data;
  }
};

TEST_F(BookmarkSlotsTest, AlternatesSnapshotsAndKeepsTheOriginalJson) {
  { std::ofstream out(base); out << "legacy"; }
  HalFile file;
  size_t size = 0;
  EXPECT_EQ(bookmarkSlots::open(base, "/books/book.epub", file, size), bookmarkSlots::ReadResult::Missing);
  ASSERT_TRUE(write("first"));
  EXPECT_EQ(load(), "first");
  ASSERT_TRUE(write("second"));
  EXPECT_EQ(load(), "second");
  ASSERT_TRUE(write("third"));
  EXPECT_EQ(load(), "third");
  EXPECT_EQ(contents(base), "legacy");
}

TEST_F(BookmarkSlotsTest, UnknownLegacyArtifactsAndOrphanSlotsAreNeverAdopted) {
  { std::ofstream out(base); out << "legacy"; }
  for (const char* suffix : {".tmp", ".bak", ".0", ".1", ".owner"}) {
    const std::string path = base + suffix;
    { std::ofstream out(path); out << "foreign data"; }
    HalFile file;
    size_t size = 0;
    EXPECT_EQ(bookmarkSlots::open(base, "/books/book.epub", file, size), bookmarkSlots::ReadResult::Unavailable) << suffix;
    EXPECT_FALSE(write("new")) << suffix;
    EXPECT_EQ(contents(path), "foreign data") << suffix;
    EXPECT_EQ(contents(base), "legacy") << suffix;
    fs::remove(path);
  }
}

TEST_F(BookmarkSlotsTest, AFlattenedPathCollisionCannotReadOrOverwriteAnotherBook) {
  ASSERT_TRUE(write("original book"));
  const auto marker = contents(base + ".owner");
  const auto slot = contents(base + ".0");
  HalFile file;
  size_t size = 0;
  EXPECT_EQ(bookmarkSlots::open(base, "/books_book.epub", file, size), bookmarkSlots::ReadResult::Unavailable);
  const std::string other = "other";
  EXPECT_FALSE(bookmarkSlots::write(base, "/books_book.epub", other.size(), writePayload, const_cast<std::string*>(&other)));
  EXPECT_EQ(contents(base + ".owner"), marker);
  EXPECT_EQ(contents(base + ".0"), slot);
  EXPECT_EQ(load(), "original book");
}

TEST_F(BookmarkSlotsTest, ReboundMarkerPreservesOwnershipAndChangesOnlyThePath) {
  ASSERT_TRUE(write("original book"));
  const auto original = contents(base + ".owner");
  const auto staged = base + ".new-owner";
  EXPECT_FALSE(bookmarkSlots::stageReboundOwner(base + ".owner", "/wrong.epub", "/new.epub", staged));
  ASSERT_TRUE(bookmarkSlots::stageReboundOwner(base + ".owner", "/books/book.epub", "/new.epub", staged));
  EXPECT_EQ(contents(base + ".owner"), original);
  fs::rename(staged, base + ".owner");
  HalFile file;
  size_t size = 0;
  EXPECT_EQ(bookmarkSlots::open(base, "/books/book.epub", file, size), bookmarkSlots::ReadResult::Unavailable);
  ASSERT_EQ(bookmarkSlots::open(base, "/new.epub", file, size), bookmarkSlots::ReadResult::Loaded);
  std::string data(size, '\0');
  ASSERT_EQ(file.read(data.data(), size), static_cast<int>(size));
  EXPECT_TRUE(file.close());
  EXPECT_EQ(data, "original book");
}

TEST_F(BookmarkSlotsTest, InterruptedWriteRetainsTheLastCommittedSnapshot) {
  { std::ofstream out(base); out << "legacy"; }
  ASSERT_TRUE(write("first"));
  const auto committed = contents(base + ".0");
  BookmarkSlotTest::writesBeforeFailure = 1;  // Header written, payload fails.
  EXPECT_FALSE(write("second"));
  EXPECT_EQ(contents(base + ".0"), committed);
  EXPECT_EQ(contents(base), "legacy");
  ASSERT_TRUE(fs::exists(base + ".1"));
  HalFile file;
  size_t size = 0;
  ASSERT_EQ(bookmarkSlots::open(base, "/books/book.epub", file, size), bookmarkSlots::ReadResult::Recovered);
  std::string recovered(size, '\0');
  ASSERT_EQ(file.read(recovered.data(), size), static_cast<int>(size));
  EXPECT_TRUE(file.close());
  EXPECT_EQ(recovered, "first");
  EXPECT_TRUE(write("third"));
  EXPECT_EQ(contents(base + ".0"), committed);
}

TEST_F(BookmarkSlotsTest, PendingSlotAliasedToLegacyOrForeignArtifactIsNeverRetired) {
  ASSERT_TRUE(write("previous"));
  BookmarkSlotTest::writesBeforeFailure = 1;
  ASSERT_FALSE(write("replacement"));
  fs::create_hard_link(base + ".1", base);
  const auto pending = contents(base + ".1");
  HalFile file;
  size_t size = 0;
  EXPECT_EQ(bookmarkSlots::open(base, "/books/book.epub", file, size), bookmarkSlots::ReadResult::LoadedWithWarning);
  EXPECT_TRUE(file.close());
  EXPECT_EQ(contents(base), pending);
  EXPECT_EQ(contents(base + ".1"), pending);
  EXPECT_FALSE(write("another"));
}

TEST_F(BookmarkSlotsTest, PendingSlotAliasedToLegacySidecarsIsNeverRetired) {
  ASSERT_TRUE(write("previous"));
  BookmarkSlotTest::writesBeforeFailure = 1;
  ASSERT_FALSE(write("replacement"));
  fs::create_directories(BookmarkSlotTest::legacyRoot);
  for (const char* suffix : {"", ".tmp", ".bak", ".owner", ".0", ".1"}) {
    const auto legacy = fs::path(BookmarkSlotTest::legacyRoot) / (std::string("books_book.json") + suffix);
    fs::create_hard_link(base + ".1", legacy);
    const auto saved = contents(legacy.string());
    HalFile file;
    size_t size = 0;
    ASSERT_EQ(bookmarkSlots::open(base, "/books/book.epub", file, size), bookmarkSlots::ReadResult::LoadedWithWarning);
    EXPECT_TRUE(file.close());
    EXPECT_EQ(contents(legacy.string()), saved);
    EXPECT_TRUE(fs::exists(base + ".1"));
    fs::remove(legacy);
  }
}

TEST_F(BookmarkSlotsTest, EveryMarkerWriteFailurePreservesTheLegacyFile) {
  for (int boundary = 0; boundary < 3; ++boundary) {
    fs::remove_all(directory);
    fs::create_directories(directory);
    { std::ofstream out(base); out << "legacy"; }
    BookmarkSlotTest::writesBeforeFailure = boundary;
    EXPECT_FALSE(write("first")) << boundary;
    EXPECT_EQ(contents(base), "legacy") << boundary;
    EXPECT_TRUE(fs::exists(base + ".owner")) << boundary;
    EXPECT_FALSE(fs::exists(base + ".0")) << boundary;
  }
}

TEST_F(BookmarkSlotsTest, EverySlotWriteAndSyncFailurePreservesThePreviousSnapshot) {
  for (int boundary = 0; boundary < 7; ++boundary) {
    fs::remove_all(directory);
    fs::create_directories(directory);
    BookmarkSlotTest::writesBeforeFailure = -1;
    BookmarkSlotTest::syncsBeforeFailure = -1;
    ASSERT_TRUE(write("previous")) << boundary;
    const auto previous = contents(base + ".0");
    const auto owner = contents(base + ".owner");
    if (boundary < 4) BookmarkSlotTest::writesBeforeFailure = boundary;
    else BookmarkSlotTest::syncsBeforeFailure = boundary - 4;
    EXPECT_FALSE(write("replacement")) << boundary;
    EXPECT_EQ(contents(base + ".0"), previous) << boundary;
    EXPECT_EQ(contents(base + ".owner"), owner) << boundary;
    ASSERT_TRUE(fs::exists(base + ".1")) << boundary;
    HalFile file;
    size_t size = 0;
    const auto status = bookmarkSlots::open(base, "/books/book.epub", file, size);
    if (status == bookmarkSlots::ReadResult::Loaded || status == bookmarkSlots::ReadResult::Recovered ||
        status == bookmarkSlots::ReadResult::LoadedWithWarning) {
      std::string data(size, '\0');
      ASSERT_EQ(file.read(data.data(), size), static_cast<int>(size));
      EXPECT_TRUE(file.close());
      EXPECT_TRUE(data == "previous" || data == "replacement") << boundary;
      if (status == bookmarkSlots::ReadResult::LoadedWithWarning) EXPECT_EQ(data, "previous");
    } else {
      EXPECT_EQ(status, bookmarkSlots::ReadResult::Unavailable) << boundary;
    }
  }
}

TEST_F(BookmarkSlotsTest, ShortWritesNeverPublishTruncatedSnapshots) {
  for (int boundary = 0; boundary < 4; ++boundary) {
    fs::remove_all(directory);
    fs::create_directories(directory);
    BookmarkSlotTest::shortWriteAfter = -1;
    ASSERT_TRUE(write("previous"));
    const auto previous = contents(base + ".0");
    BookmarkSlotTest::shortWriteAfter = boundary;
    EXPECT_FALSE(write("replacement payload")) << boundary;
    EXPECT_EQ(contents(base + ".0"), previous) << boundary;
    HalFile file;
    size_t size = 0;
    const auto status = bookmarkSlots::open(base, "/books/book.epub", file, size);
    if (status == bookmarkSlots::ReadResult::Loaded || status == bookmarkSlots::ReadResult::Recovered ||
        status == bookmarkSlots::ReadResult::LoadedWithWarning) {
      std::string data(size, '\0');
      ASSERT_EQ(file.read(data.data(), size), static_cast<int>(size));
      EXPECT_TRUE(file.close());
      EXPECT_EQ(data, "previous");
    } else {
      EXPECT_EQ(status, bookmarkSlots::ReadResult::Unavailable);
    }
  }
}

TEST_F(BookmarkSlotsTest, LargePayloadHasNoSmallArtificialLimit) {
  const std::string payload(300U * 1024U, 'x');
  ASSERT_TRUE(write(payload));
  EXPECT_EQ(load(), payload);
}

TEST_F(BookmarkSlotsTest, CrossLinkedRecoveryFileBlocksReuse) {
  ASSERT_TRUE(write("first"));
  ASSERT_TRUE(write("second"));
  fs::create_hard_link(base + ".0", base);
  const auto original = contents(base);
  EXPECT_FALSE(write("third"));
  EXPECT_EQ(contents(base), original);
  EXPECT_EQ(load(), "second");
}

TEST_F(BookmarkSlotsTest, FailedMarkerSyncDoesNotReplaceLegacyJson) {
  { std::ofstream out(base); out << "legacy"; }
  BookmarkSlotTest::failNextSync = true;
  EXPECT_FALSE(write("first"));
  EXPECT_EQ(contents(base), "legacy");
  EXPECT_TRUE(fs::exists(base + ".owner"));
  EXPECT_FALSE(fs::exists(base + ".0"));
}
}  // namespace
