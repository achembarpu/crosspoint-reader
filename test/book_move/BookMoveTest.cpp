#include <CrossPointState.h>
#include <HalStorage.h>
#include <RecentBooksStore.h>
#include <gtest/gtest.h>
#include <nvs.h>

#include <functional>

#include "ProtectedBookMove.h"
#include "ProtectedFileReplacement.h"

bool isPathDefinitelyAbsent(const std::string& path) { return !fake::files.count(path); }
bool replacementPending = false;
bool ProtectedFileReplacement::hasPending() { return replacementPending; }
namespace {
constexpr const char* SRC = "/books/book.epub";
constexpr const char* DST = "/books/renamed.epub";
std::string cache(const std::string& path) {
  return "/.crosspoint/epub_" + std::to_string(std::hash<std::string>{}(path));
}
std::string clipping(const std::string& path) {
  return "/.crosspoint/clippings/epub_" + std::to_string(std::hash<std::string>{}(path)) + ".bin";
}
class BookMoveTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake_nvs::reset();
    fakeState = {};
    fakeRecent = {};
    replacementPending = false;
    fake::add("/.crosspoint", "", true);
    fake::add("/books", "", true);
    fake::add("/.crosspoint/bookmarks", "", true);
    fake::add("/.crosspoint/clippings", "", true);
    fake::add(cache(SRC), "", true);
    fake::add(SRC, "book bytes");
    fake::add(cache(SRC) + "/progress.bin", "progress");
    fake::add(cache(SRC) + "/links.bin", "links");
    fake::add(cache(SRC) + "/thumb_120.bmp", "thumbnail");
    fake::add(cache(SRC) + "/custom", "", true);
    fake::add(cache(SRC) + "/custom/notes", "unknown user state");
    fake::add("/.crosspoint/bookmarks/books_book.json", "bookmark");
    fake::add(clipping(SRC), "clipping");
    fake::add(std::string(SRC) + ".key", "key");
    fake::add(std::string(SRC) + ".rights", "rights");
    fakeState.openEpubPath = SRC;
    fake::add(fakeState.getFilePath(), SRC);
    fakeRecent.books.push_back({SRC, cache(SRC) + "/thumb_[HEIGHT].bmp"});
    fake::add(fakeRecent.getFilePath(), SRC);
  }
};
TEST_F(BookMoveTest, MovesBookAndKeepsAllReadingState) {
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::Moved);
  EXPECT_FALSE(fake::files.count(SRC));
  EXPECT_EQ(fake::files.at(DST)->bytes, "book bytes");
  EXPECT_EQ(fake::files.at(cache(DST) + "/progress.bin")->bytes, "progress");
  EXPECT_EQ(fake::files.at(cache(DST) + "/links.bin")->bytes, "links");
  EXPECT_EQ(fake::files.at(cache(DST) + "/thumb_120.bmp")->bytes, "thumbnail");
  EXPECT_EQ(fakeRecent.books[0].coverBmpPath, cache(DST) + "/thumb_[HEIGHT].bmp");
  EXPECT_EQ(fake::files.at(cache(DST) + "/custom/notes")->bytes, "unknown user state");
  EXPECT_EQ(fake::files.at("/.crosspoint/bookmarks/books_renamed.json")->bytes, "bookmark");
  EXPECT_EQ(fake::files.at(clipping(DST))->bytes, "clipping");
  EXPECT_EQ(fake::files.at(std::string(DST) + ".key")->bytes, "key");
  EXPECT_EQ(fake::files.at(std::string(DST) + ".rights")->bytes, "rights");
  EXPECT_EQ(fakeState.openEpubPath, DST);
  EXPECT_EQ(fakeRecent.books[0].path, DST);
  EXPECT_EQ(fake::files.at(cache(SRC) + "/progress.bin")->bytes, "progress");
  EXPECT_FALSE(protectedbookmove::hasPending());
}
TEST_F(BookMoveTest, CollisionRejectsWithoutTouchingSourceOrTargetState) {
  fake::add(cache(DST), "", true);
  fake::add(cache(DST) + "/progress.bin", "older user state");
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::NotStarted);
  EXPECT_EQ(fake::files.at(SRC)->bytes, "book bytes");
  EXPECT_EQ(fake::files.at(cache(DST) + "/progress.bin")->bytes, "older user state");
  EXPECT_FALSE(protectedbookmove::hasPending());
}
TEST_F(BookMoveTest, OtherJournalAndUnknownGeneratedChildrenBlockMove) {
  replacementPending = true;
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::RecoveryRequired);
  replacementPending = false;
  fake::add(cache(SRC) + "/sections", "", true);
  fake::add(cache(SRC) + "/sections/unknown.user", "valuable");
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::NotStarted);
  EXPECT_EQ(fake::files.at(cache(SRC) + "/sections/unknown.user")->bytes, "valuable");
  EXPECT_EQ(fake::files.at(SRC)->bytes, "book bytes");
  EXPECT_FALSE(protectedbookmove::hasPending());
}
TEST_F(BookMoveTest, RejectsMovingProtectionSidecarsAlone) {
  for (const char* suffix : {".key", ".rights", ".key.tmp", ".rights.tmp", ".KEY.TMP"}) {
    const std::string sidecar = std::string(SRC) + suffix;
    fake::add(sidecar, "protection");
    EXPECT_EQ(protectedbookmove::move(sidecar, "/books/detached"), protectedbookmove::Result::NotStarted);
    EXPECT_EQ(protectedbookmove::move(SRC, std::string(DST) + suffix), protectedbookmove::Result::NotStarted);
    EXPECT_EQ(fake::files.at(sidecar)->bytes, "protection");
    EXPECT_EQ(fake::files.at(SRC)->bytes, "book bytes");
    EXPECT_FALSE(protectedbookmove::hasPending());
  }
}
TEST_F(BookMoveTest, FailedCopyRemovesOnlyOwnedTargetsAndKeepsOriginal) {
  fake::failWritePath = DST;
  fake::writesUntilFailure = 0;
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::NotStarted);
  EXPECT_EQ(fake::files.at(SRC)->bytes, "book bytes");
  EXPECT_EQ(fake::files.at(cache(SRC) + "/progress.bin")->bytes, "progress");
  EXPECT_EQ(fake::files.at(fakeState.getFilePath())->bytes, SRC);
  EXPECT_FALSE(fake::files.count(DST));
  EXPECT_FALSE(fake::files.count(cache(DST)));
  EXPECT_FALSE(fake::files.count("/.crosspoint/bookmarks/books_renamed.json"));
  EXPECT_FALSE(fake::files.count(clipping(DST)));
  EXPECT_FALSE(protectedbookmove::hasPending());
}
TEST_F(BookMoveTest, FailedOwnedTargetCleanupKeepsRecoveryGate) {
  fake::failWritePath = DST;
  fake::writesUntilFailure = 0;
  fake::failRemove.insert(DST);
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::RecoveryRequired);
  EXPECT_EQ(fake::files.at(SRC)->bytes, "book bytes");
  EXPECT_EQ(fake::files.at(cache(SRC) + "/progress.bin")->bytes, "progress");
  EXPECT_TRUE(fake::files.count(DST));
  EXPECT_TRUE(protectedbookmove::hasPending());
  std::string destination, directory;
  EXPECT_TRUE(protectedbookmove::pendingInfo(destination, directory));
  EXPECT_EQ(destination, DST);
  EXPECT_TRUE(fake::files.count(directory + "/INFO.TXT"));
  EXPECT_TRUE(fake::files.count(directory + "/STATE.BAK"));
}
TEST_F(BookMoveTest, FailedNestedCacheCopyRollsBackOwnedTree) {
  fake::failWritePath = cache(DST) + "/custom/notes";
  fake::writesUntilFailure = 0;
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::NotStarted);
  EXPECT_EQ(fake::files.at(cache(SRC) + "/custom/notes")->bytes, "unknown user state");
  EXPECT_EQ(fake::files.at(SRC)->bytes, "book bytes");
  EXPECT_FALSE(fake::files.count(cache(DST)));
  EXPECT_FALSE(protectedbookmove::hasPending());
}
TEST_F(BookMoveTest, FailedJournalClearKeepsRecoveryGate) {
  fake::failWritePath = DST;
  fake::writesUntilFailure = 0;
  fake_nvs::commitsUntilFailure = 1;
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::RecoveryRequired);
  EXPECT_EQ(fake::files.at(SRC)->bytes, "book bytes");
  EXPECT_TRUE(protectedbookmove::hasPending());
}
TEST_F(BookMoveTest, FailedReferenceWritePreservesBackupsAndSource) {
  fakeState.failSave = true;
  EXPECT_EQ(protectedbookmove::move(SRC, DST), protectedbookmove::Result::RecoveryRequired);
  EXPECT_EQ(fake::files.at(SRC)->bytes, "book bytes");
  EXPECT_EQ(fake::files.at(DST)->bytes, "book bytes");
  EXPECT_TRUE(protectedbookmove::hasPending());
  std::string destination, directory;
  ASSERT_TRUE(protectedbookmove::pendingInfo(destination, directory));
  EXPECT_EQ(fake::files.at(directory + "/STATE.BAK")->bytes, SRC);
  EXPECT_EQ(fake::files.at(directory + "/RECENT.BAK")->bytes, SRC);
  const std::string info = fake::files.at(directory + "/INFO.TXT")->bytes;
  EXPECT_NE(info.find("Backups may be incomplete"), std::string::npos);
  EXPECT_NE(info.find("Reset recovery does not restore state.json or recent.json"), std::string::npos);
}
}  // namespace
