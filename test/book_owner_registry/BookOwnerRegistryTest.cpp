#include <HalStorage.h>
#include <gtest/gtest.h>
#include <nvs.h>

#include <cstring>
#include <functional>

#include "BookOwnerAccess.h"
#include "BookOwnerRegistry.h"
#include "BookmarkUtil.h"

bool isPathDefinitelyAbsent(const std::string& path) { return fake::files.count(path) == 0; }

namespace {
using namespace bookowner;
constexpr const char* DIR = "/.crosspoint/.bookowners";
constexpr const char* LOG = "/.crosspoint/.bookowners/OWNERS.DAT";

Binding binding(const char* path, unsigned id, unsigned key) {
  Binding result{};
  snprintf(result.path.data(), result.path.size(), "%s", path);
  snprintf(result.cachePath.data(), result.cachePath.size(), "/.crosspoint/epub_%u", key);
  snprintf(result.bookmarkPath.data(), result.bookmarkPath.size(), "/.crosspoint/bookmarks/book%u.json", key);
  snprintf(result.clippingPath.data(), result.clippingPath.size(), "/.crosspoint/clippings/epub_%u.bin", key);
  result.owner[0] = static_cast<uint8_t>(id);
  result.digest[0] = static_cast<uint8_t>(id + 1);
  result.contentSize = 1024 + id;
  return result;
}

class BookOwnerRegistryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake_nvs::reset();
    fake::add("/.crosspoint", "", true);
  }
  Binding first = binding("/books/a.epub", 1, 10);
  Binding second = binding("/books/other.epub", 2, 20);
};

TEST_F(BookOwnerRegistryTest, MoveRetiresOldPathAndSupportsRoundTrip) {
  EXPECT_EQ(lookup(first.path.data(), second), Result::NotInitialized);
  ASSERT_EQ(initialize(), Result::Ok);
  ASSERT_EQ(claim(first), Result::Ok);
  Binding actual{};
  EXPECT_EQ(lookup("/books/A.epub", actual), Result::Ok);
  EXPECT_EQ(actual.owner, first.owner);
  EXPECT_EQ(actual.digest, first.digest);
  EXPECT_EQ(actual.contentSize, first.contentSize);
  ASSERT_EQ(bookowner::move("/books/a.epub", "/books/b.epub", first.owner), Result::Ok);
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Retired);
  EXPECT_EQ(lookup("/books/b.epub", actual), Result::Ok);
  EXPECT_EQ(actual.owner, first.owner);
  EXPECT_STREQ(actual.cachePath.data(), first.cachePath.data());
  ASSERT_EQ(bookowner::move("/books/b.epub", "/books/a.epub", first.owner), Result::Ok);
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Ok);
  EXPECT_EQ(lookup("/books/b.epub", actual), Result::Retired);
}

TEST_F(BookOwnerRegistryTest, LegacyCollisionsAndOwnerReuseCannotBeClaimed) {
  ASSERT_EQ(initialize(), Result::Ok);
  ASSERT_EQ(claim(first), Result::Ok);
  snprintf(second.bookmarkPath.data(), second.bookmarkPath.size(), "%s", "/.CROSSPOINT/BOOKMARKS/BOOK10.JSON");
  EXPECT_EQ(claim(second), Result::Conflict);
  OwnerId reserved{};
  EXPECT_EQ(lookupReservation(second, reserved), Result::Ok);
  EXPECT_EQ(reserved, first.owner);
  second = binding("/books/other.epub", 1, 20);
  EXPECT_EQ(claim(second), Result::Conflict);
  second = binding("/books/A.EPUB", 2, 20);
  EXPECT_EQ(claim(second), Result::Conflict);
}

TEST_F(BookOwnerRegistryTest, RetiredPathCanBeClaimedWithoutReusingOldState) {
  ASSERT_EQ(initialize(), Result::Ok);
  ASSERT_EQ(claim(first), Result::Ok);
  ASSERT_EQ(bookowner::move("/books/a.epub", "/books/b.epub", first.owner), Result::Ok);
  second = binding("/books/a.epub", 2, 20);
  ASSERT_EQ(claim(second), Result::Ok);
  Binding actual{};
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Ok);
  EXPECT_EQ(actual.owner, second.owner);
  EXPECT_EQ(lookup("/books/b.epub", actual), Result::Ok);
  EXPECT_EQ(actual.owner, first.owner);
  EXPECT_EQ(bookowner::move("/books/b.epub", "/books/a.epub", first.owner), Result::Conflict);
}

TEST_F(BookOwnerRegistryTest, ExistingUnknownStoreAndMissingNvsAreNeverAdopted) {
  fake::add(DIR, "", true);
  fake::add(LOG, "user data");
  EXPECT_EQ(initialize(), Result::Unavailable);
  EXPECT_EQ(fake::files.at(LOG)->bytes, "user data");
  Binding actual{};
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Unavailable);
}

TEST_F(BookOwnerRegistryTest, FailedCommitKeepsCommittedPrefixAndDoesNotTruncateTail) {
  ASSERT_EQ(initialize(), Result::Ok);
  const std::string header = fake::files.at(LOG)->bytes;
  fake_nvs::failCommit = true;
  EXPECT_EQ(claim(first), Result::Unavailable);
  fake_nvs::failCommit = false;
  const std::string uncertainTail = fake::files.at(LOG)->bytes;
  EXPECT_GT(uncertainTail.size(), header.size());
  Binding actual{};
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Missing);
  EXPECT_EQ(claim(second), Result::Unavailable);
  EXPECT_EQ(fake::files.at(LOG)->bytes, uncertainTail);
}

TEST_F(BookOwnerRegistryTest, ExternalTailIsNotOverwrittenAndCommittedEntriesStayReadable) {
  ASSERT_EQ(initialize(), Result::Ok);
  ASSERT_EQ(claim(first), Result::Ok);
  fake::files.at(LOG)->bytes += "unknown trailing data";
  const std::string contents = fake::files.at(LOG)->bytes;
  Binding actual{};
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Ok);
  EXPECT_EQ(bookowner::move("/books/a.epub", "/books/b.epub", first.owner), Result::Unavailable);
  EXPECT_EQ(fake::files.at(LOG)->bytes, contents);
}

TEST_F(BookOwnerRegistryTest, CorruptCommittedRecordAndWrongCardFailClosed) {
  ASSERT_EQ(initialize(), Result::Ok);
  ASSERT_EQ(claim(first), Result::Ok);
  ASSERT_EQ(claim(second), Result::Ok);
  const std::string valid = fake::files.at(LOG)->bytes;
  fake::files.at(LOG)->bytes.back() ^= 1;
  Binding actual = binding("/sentinel.epub", 9, 99);
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Unavailable);
  EXPECT_STREQ(actual.path.data(), "/sentinel.epub");
  EXPECT_EQ(initialize(), Result::Unavailable);
  EXPECT_EQ(claim(second), Result::Unavailable);
  fake::files.at(LOG)->bytes = valid;
  fake::files.at(LOG)->bytes[4] ^= 1;
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Unavailable);
  fake::files.at(LOG)->bytes = valid;
  fake_nvs::reset();
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Unavailable);
}

TEST_F(BookOwnerRegistryTest, InvalidPathsAndIdentityAreRejectedBeforeStorageChanges) {
  ASSERT_EQ(initialize(), Result::Ok);
  const std::string original = fake::files.at(LOG)->bytes;
  Binding invalid = first;
  snprintf(invalid.path.data(), invalid.path.size(), "/books/caf\xc3\xa9.epub");
  EXPECT_EQ(claim(invalid), Result::Invalid);
  invalid = first;
  snprintf(invalid.bookmarkPath.data(), invalid.bookmarkPath.size(), "/.crosspoint/bookmarks/BOOK~1.JSON");
  EXPECT_EQ(claim(invalid), Result::Invalid);
  invalid = first;
  invalid.digest.fill(0);
  EXPECT_EQ(claim(invalid), Result::Invalid);
  Binding actual{};
  EXPECT_EQ(lookup(std::string("/books/a\0.epub", 14), actual), Result::Invalid);
  EXPECT_EQ(fake::files.at(LOG)->bytes, original);
}

TEST_F(BookOwnerRegistryTest, StorageAndNvsFaultsFailClosed) {
  fake_nvs::failOpen = true;
  EXPECT_EQ(initialize(), Result::Unavailable);
  fake_nvs::failOpen = false;
  ASSERT_EQ(initialize(), Result::Ok);
  fake::failWritePath = LOG;
  fake::writesUntilFailure = 0;
  EXPECT_EQ(claim(first), Result::Unavailable);
  fake::failWritePath.clear();
  fake::writesUntilFailure = -1;
  ASSERT_EQ(claim(first), Result::Ok);
  fake::failReadPath = LOG;
  fake::readsUntilFailure = 0;
  Binding actual{};
  EXPECT_EQ(lookup("/books/a.epub", actual), Result::Unavailable);
  EXPECT_EQ(claim(second), Result::Unavailable);
}

TEST_F(BookOwnerRegistryTest, UninitializedRegistryPreservesLegacyPathsIncludingOnEmptyCards) {
  EXPECT_TRUE(bookowneraccess::mayUseLegacyState("/books/caf\xc3\xa9.epub"));
  fake::files.erase("/.crosspoint");
  EXPECT_EQ(status(), Result::NotInitialized);
  EXPECT_TRUE(bookowneraccess::mayUseLegacyState("/books/caf\xc3\xa9.epub"));
}

TEST_F(BookOwnerRegistryTest, ConsumerBlocksRetiredAndReservedLegacyState) {
  ASSERT_EQ(initialize(), Result::Ok);
  const std::string ownedPath = "/books/a_b.epub";
  const std::string collision = "/books/a/b.epub";
  const auto hash = std::to_string(std::hash<std::string>{}(ownedPath));
  Binding owned = binding(ownedPath.c_str(), 1, 1);
  snprintf(owned.cachePath.data(), owned.cachePath.size(), "/.crosspoint/epub_%s", hash.c_str());
  snprintf(owned.clippingPath.data(), owned.clippingPath.size(), "/.crosspoint/clippings/epub_%s.bin", hash.c_str());
  snprintf(owned.bookmarkPath.data(), owned.bookmarkPath.size(), "%s",
           BookmarkUtil::getBookmarkPath(ownedPath).c_str());
  ASSERT_EQ(claim(owned), Result::Ok);
  EXPECT_FALSE(bookowneraccess::mayUseLegacyState(ownedPath));
  EXPECT_FALSE(bookowneraccess::mayUseLegacyState(collision));
  EXPECT_TRUE(bookowneraccess::mayUseLegacyState("/books/unrelated.epub"));
  ASSERT_EQ(bookowner::move(ownedPath, "/books/moved.epub", owned.owner), Result::Ok);
  EXPECT_FALSE(bookowneraccess::mayUseLegacyState(ownedPath));
  EXPECT_FALSE(bookowneraccess::mayUseLegacyState("/books/moved.epub"));
}

TEST_F(BookOwnerRegistryTest, ConsumerFailsClosedOnFaultsAndUnsupportedSpelling) {
  ASSERT_EQ(initialize(), Result::Ok);
  EXPECT_FALSE(bookowneraccess::mayUseLegacyState("/books/caf\xc3\xa9.epub"));
  fake::exactPath = false;
  EXPECT_FALSE(bookowneraccess::mayUseLegacyState("/books/other.epub"));
  fake::exactPath = true;
  fake::files.at(LOG)->bytes[0] ^= 1;
  EXPECT_FALSE(bookowneraccess::mayUseLegacyState("/books/other.epub"));
  fake_nvs::reset();
  EXPECT_FALSE(bookowneraccess::mayUseLegacyState("/books/other.epub"));
}

TEST_F(BookOwnerRegistryTest, OwnerStatePathsAreDistinctAndRejectZeroIdentity) {
  OwnerStatePaths paths{};
  snprintf(paths.cache.data(), paths.cache.size(), "sentinel");
  EXPECT_FALSE(ownerStatePaths(OwnerId{}, paths));
  EXPECT_STREQ(paths.cache.data(), "sentinel");
  ASSERT_TRUE(ownerStatePaths(first.owner, paths));
  EXPECT_STREQ(paths.cache.data(), "/.crosspoint/.bookowners/state/01000000000000000000000000000000/cache");
  EXPECT_STREQ(paths.bookmarks.data(),
               "/.crosspoint/.bookowners/state/01000000000000000000000000000000/bookmarks.json");
  EXPECT_STREQ(paths.clippings.data(), "/.crosspoint/.bookowners/state/01000000000000000000000000000000/clippings.bin");
  EXPECT_STREQ(paths.key.data(), "/.crosspoint/.bookowners/state/01000000000000000000000000000000/book.key");
  EXPECT_STREQ(paths.rights.data(), "/.crosspoint/.bookowners/state/01000000000000000000000000000000/book.rights");
  OwnerStatePaths other{};
  ASSERT_TRUE(ownerStatePaths(second.owner, other));
  EXPECT_STRNE(paths.cache.data(), other.cache.data());
}

TEST_F(BookOwnerRegistryTest, AssociationIntentSurvivesReopenPreservesLegacyAndBlocksMoves) {
  ASSERT_EQ(initialize(), Result::Ok);
  ASSERT_EQ(claim(first), Result::Ok);
  fake::add(first.bookmarkPath.data(), "unidentified legacy data");
  uint8_t pending = 255;
  ASSERT_EQ(legacyAssociationPending(first.path.data(), first.owner, pending), Result::Ok);
  EXPECT_EQ(pending, 0);
  ASSERT_EQ(beginLegacyAssociation(first.path.data(), first.owner, Cache | Bookmarks), Result::Ok);
  const auto length = fake::files.at(LOG)->bytes.size();
  EXPECT_EQ(beginLegacyAssociation(first.path.data(), first.owner, Cache | Bookmarks), Result::Ok);
  EXPECT_EQ(fake::files.at(LOG)->bytes.size(), length);
  ASSERT_EQ(legacyAssociationPending(first.path.data(), first.owner, pending), Result::Ok);
  EXPECT_EQ(pending, Cache | Bookmarks);
  EXPECT_EQ(beginLegacyAssociation(first.path.data(), first.owner, 0), Result::Invalid);
  EXPECT_EQ(bookowner::move(first.path.data(), "/books/b.epub", first.owner), Result::Conflict);
  EXPECT_EQ(fake::files.at(first.bookmarkPath.data())->bytes, "unidentified legacy data");
  EXPECT_EQ(legacyAssociationPending(first.path.data(), second.owner, pending), Result::Conflict);
  ASSERT_EQ(cancelLegacyAssociation(first.path.data(), first.owner, Cache), Result::Ok);
  ASSERT_EQ(legacyAssociationPending(first.path.data(), first.owner, pending), Result::Ok);
  EXPECT_EQ(pending, Bookmarks);
  EXPECT_EQ(bookowner::move(first.path.data(), "/books/b.epub", first.owner), Result::Conflict);
  ASSERT_EQ(cancelLegacyAssociation(first.path.data(), first.owner, Bookmarks), Result::Ok);
  ASSERT_EQ(legacyAssociationPending(first.path.data(), first.owner, pending), Result::Ok);
  EXPECT_EQ(pending, 0);
  EXPECT_EQ(bookowner::move(first.path.data(), "/books/b.epub", first.owner), Result::Ok);
  EXPECT_EQ(fake::files.at(first.bookmarkPath.data())->bytes, "unidentified legacy data");
}

TEST_F(BookOwnerRegistryTest, InterruptedAssociationKeepsCommittedStateAndUnknownTail) {
  ASSERT_EQ(initialize(), Result::Ok);
  ASSERT_EQ(claim(first), Result::Ok);
  fake::add(first.bookmarkPath.data(), "legacy");
  fake_nvs::failCommit = true;
  EXPECT_EQ(beginLegacyAssociation(first.path.data(), first.owner, Bookmarks), Result::Unavailable);
  fake_nvs::failCommit = false;
  const auto uncertainTail = fake::files.at(LOG)->bytes;
  uint8_t pending = 255;
  ASSERT_EQ(legacyAssociationPending(first.path.data(), first.owner, pending), Result::Ok);
  EXPECT_EQ(pending, 0);
  EXPECT_EQ(beginLegacyAssociation(first.path.data(), first.owner, Bookmarks), Result::Unavailable);
  EXPECT_EQ(fake::files.at(LOG)->bytes, uncertainTail);
  EXPECT_EQ(fake::files.at(first.bookmarkPath.data())->bytes, "legacy");
  fake::failReadPath = LOG;
  fake::readsUntilFailure = 0;
  pending = 255;
  EXPECT_EQ(legacyAssociationPending(first.path.data(), first.owner, pending), Result::Unavailable);
  EXPECT_EQ(pending, 255);
}

TEST_F(BookOwnerRegistryTest, InterruptedCancellationDoesNotUnblockMove) {
  ASSERT_EQ(initialize(), Result::Ok);
  ASSERT_EQ(claim(first), Result::Ok);
  ASSERT_EQ(beginLegacyAssociation(first.path.data(), first.owner, Bookmarks | Key), Result::Ok);
  fake_nvs::failCommit = true;
  EXPECT_EQ(cancelLegacyAssociation(first.path.data(), first.owner, Bookmarks | Key), Result::Unavailable);
  fake_nvs::failCommit = false;
  uint8_t pending = 0;
  ASSERT_EQ(legacyAssociationPending(first.path.data(), first.owner, pending), Result::Ok);
  EXPECT_EQ(pending, Bookmarks | Key);
  EXPECT_EQ(bookowner::move(first.path.data(), "/books/b.epub", first.owner), Result::Conflict);
}
}  // namespace
