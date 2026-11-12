#include <BookKey.h>
#include <HalStorage.h>
#include <gtest/gtest.h>
#include <nvs.h>

#include "LcpInstallJournal.h"
#include "ProtectedFileReplacement.h"
#include "SafeDownloadFile.h"

bool invalidateBookDerivedCache(const std::string&) { return true; }
bool isPathDefinitelyAbsent(const std::string& path) { return !fake::files.count(path); }
namespace {
bool noReadingState = true;
bool sidecarsAbsent(const std::string& path) {
  for (const char* suffix : {".key.tmp", ".rights", ".rights.tmp", ".meta.json"})
    if (!isPathDefinitelyAbsent(path + suffix)) return false;
  return true;
}
}  // namespace
bool bookStateDefinitelyAbsent(const std::string& path) {
  return noReadingState && isPathDefinitelyAbsent(path) && isPathDefinitelyAbsent(path + ".key") &&
         sidecarsAbsent(path);
}
bool bookStateDefinitelyAbsentExceptBook(const std::string& path) {
  return noReadingState && !isPathDefinitelyAbsent(path) && isPathDefinitelyAbsent(path + ".key") &&
         sidecarsAbsent(path);
}
bool bookStateDefinitelyAbsentExceptBookAndKey(const std::string& path) {
  return noReadingState && !isPathDefinitelyAbsent(path) && !isPathDefinitelyAbsent(path + ".key") &&
         sidecarsAbsent(path);
}
namespace bookkey {
bool write(const std::string& path, const uint8_t* key, size_t size, int64_t expiry) {
  if (size != MAX_KEY_LEN) return false;
  std::string contents(reinterpret_cast<const char*>(&expiry), sizeof(expiry));
  contents.append(reinterpret_cast<const char*>(key), size);
  fake::add(path + ".key", contents);
  return true;
}
size_t read(const std::string& path, uint8_t (&key)[MAX_KEY_LEN], int64_t* expiry) {
  const auto it = fake::files.find(path + ".key");
  if (it == fake::files.end() || it->second->bytes.size() != sizeof(*expiry) + MAX_KEY_LEN) return 0;
  memcpy(expiry, it->second->bytes.data(), sizeof(*expiry));
  memcpy(key, it->second->bytes.data() + sizeof(*expiry), MAX_KEY_LEN);
  return MAX_KEY_LEN;
}
}  // namespace bookkey

namespace {
constexpr const char* BOOK = "/books/license.epub";
constexpr const char* PROGRESS = "/.crosspoint/epub_other/progress.bin";
const std::string BOOK_BYTES = "PK\003\004 validated private book bytes";
class LcpInstallJournalTest : public ::testing::Test {
 protected:
  uint8_t key[bookkey::MAX_KEY_LEN]{};
  void SetUp() override {
    fake::reset();
    lcp_test_nvs::reset();
    transferadmission::clearAfterRecovery();
    noReadingState = true;
    fake::add("/.crosspoint", "", true);
    fake::add("/books", "", true);
    fake::add(PROGRESS, "other book progress");
    for (size_t i = 0; i < sizeof(key); ++i) key[i] = static_cast<uint8_t>(i);
  }
  void stage(LcpInstallJournal& journal) {
    ASSERT_TRUE(journal.begin(BOOK));
    ASSERT_TRUE(journal.stageKey(key, sizeof(key), 1234));
    fake::add(journal.stagedBook(), BOOK_BYTES);
  }
  void reboot() {
    transferadmission::clearAfterRecovery();
    ASSERT_NE(ProtectedFileReplacement::recover(invalidateBookDerivedCache, isPathDefinitelyAbsent),
              ProtectedFileReplacement::RecoveryResult::RecoveryRequired);
  }
  void installed() {
    ASSERT_EQ(fake::files.at(BOOK)->bytes, BOOK_BYTES);
    uint8_t actual[bookkey::MAX_KEY_LEN]{};
    int64_t expiry = 0;
    ASSERT_EQ(bookkey::read(BOOK, actual, &expiry), sizeof(key));
    EXPECT_EQ(memcmp(actual, key, sizeof(key)), 0);
    EXPECT_EQ(expiry, 1234);
    EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "other book progress");
  }
};

TEST_F(LcpInstallJournalTest, PublishesBothAndExcludesUnrelatedTransfers) {
  LcpInstallJournal journal;
  stage(journal);
  EXPECT_TRUE(transferadmission::isBusy());
  SafeDownloadFile other;
  EXPECT_FALSE(other.begin("/books/other.epub"));
  ASSERT_TRUE(journal.commit());
  EXPECT_FALSE(transferadmission::isBusy());
  installed();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::NoPending);
}

TEST_F(LcpInstallJournalTest, KeyPublicationFailureRollsForwardAfterRestart) {
  LcpInstallJournal journal;
  stage(journal);
  fake::failWritePath = std::string(BOOK) + ".key";
  fake::writesUntilFailure = 0;
  EXPECT_FALSE(journal.commit());
  EXPECT_TRUE(transferadmission::needsRecovery());
  ASSERT_EQ(fake::files.at(BOOK)->bytes, BOOK_BYTES);
  EXPECT_FALSE(fake::files.count(std::string(BOOK) + ".key"));
  fake::failWritePath.clear();
  fake::writesUntilFailure = -1;
  reboot();
  ASSERT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::Recovered);
  installed();
}

TEST_F(LcpInstallJournalTest, ForeignBookAfterInterruptionIsNeverOverwritten) {
  LcpInstallJournal journal;
  stage(journal);
  fake::failWritePath = std::string(BOOK) + ".key";
  fake::writesUntilFailure = 0;
  EXPECT_FALSE(journal.commit());
  fake::files.at(BOOK)->bytes = "externally replaced book";
  fake::failWritePath.clear();
  fake::writesUntilFailure = -1;
  reboot();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::RecoveryRequired);
  EXPECT_EQ(fake::files.at(BOOK)->bytes, "externally replaced book");
  EXPECT_FALSE(fake::files.count(std::string(BOOK) + ".key"));
}

TEST_F(LcpInstallJournalTest, MissingCardMarkerNeverPublishesStagedFiles) {
  LcpInstallJournal journal;
  stage(journal);
  fake::failWritePath = BOOK;
  fake::writesUntilFailure = 0;
  EXPECT_FALSE(journal.commit());
  std::string destination, directory;
  ASSERT_TRUE(LcpInstallJournal::pendingInfo(destination, directory));
  fake::files.erase(directory + "/CARD.MET");
  fake::failWritePath.clear();
  fake::writesUntilFailure = -1;
  reboot();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::RecoveryRequired);
  EXPECT_FALSE(fake::files.count(BOOK));
  EXPECT_FALSE(fake::files.count(std::string(BOOK) + ".key"));
}

TEST_F(LcpInstallJournalTest, InterruptedPreparationDoesNotTouchPublicFiles) {
  auto* interrupted = new LcpInstallJournal();  // Model power loss: the destructor never ran.
  stage(*interrupted);
  fake::add(BOOK, "external book");
  fake::add(std::string(BOOK) + ".key", "external key");
  reboot();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::Recovered);
  EXPECT_EQ(fake::files.at(BOOK)->bytes, "external book");
  EXPECT_EQ(fake::files.at(std::string(BOOK) + ".key")->bytes, "external key");
}

TEST_F(LcpInstallJournalTest, ExistingSidecarsAndStateBlockBeforeJournalCreation) {
  fake::add(std::string(BOOK) + ".key.tmp", "user sidecar");
  {
    LcpInstallJournal journal;
    EXPECT_FALSE(journal.begin(BOOK));
  }
  EXPECT_EQ(fake::files.at(std::string(BOOK) + ".key.tmp")->bytes, "user sidecar");
  EXPECT_FALSE(lcp_test_nvs::records.count("xplcp"));
  fake::files.erase(std::string(BOOK) + ".key.tmp");
  noReadingState = false;
  {
    LcpInstallJournal journal;
    EXPECT_FALSE(journal.begin(BOOK));
  }
  EXPECT_FALSE(lcp_test_nvs::records.count("xplcp"));
  EXPECT_FALSE(transferadmission::isBusy());
}

TEST_F(LcpInstallJournalTest, FailedReadyRecordNeverPublishesEitherFile) {
  LcpInstallJournal journal;
  stage(journal);
  lcp_test_nvs::failCommitNamespace = "xplcp";
  lcp_test_nvs::commitsBeforeFailure = 0;
  EXPECT_FALSE(journal.commit());
  EXPECT_FALSE(fake::files.count(BOOK));
  EXPECT_FALSE(fake::files.count(std::string(BOOK) + ".key"));
  lcp_test_nvs::failCommitNamespace.clear();
  reboot();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::Recovered);
  EXPECT_FALSE(fake::files.count(BOOK));
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "other book progress");
}

TEST_F(LcpInstallJournalTest, FailedJournalClearAcceptsOnlyMatchingPublishedFiles) {
  LcpInstallJournal journal;
  stage(journal);
  lcp_test_nvs::failCommitNamespace = "xplcp";
  lcp_test_nvs::commitsBeforeFailure = 1;  // Ready is durable; clearing fails.
  EXPECT_FALSE(journal.commit());
  installed();
  lcp_test_nvs::failCommitNamespace.clear();
  reboot();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::Recovered);
  installed();
}

TEST_F(LcpInstallJournalTest, ForeignKeyAfterInterruptionIsNeverOverwritten) {
  LcpInstallJournal journal;
  stage(journal);
  fake::failWritePath = std::string(BOOK) + ".key";
  fake::writesUntilFailure = 0;
  EXPECT_FALSE(journal.commit());
  fake::add(std::string(BOOK) + ".key", "external key");
  fake::failWritePath.clear();
  fake::writesUntilFailure = -1;
  reboot();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::RecoveryRequired);
  EXPECT_EQ(fake::files.at(std::string(BOOK) + ".key")->bytes, "external key");
  EXPECT_EQ(fake::files.at(BOOK)->bytes, BOOK_BYTES);
}

TEST_F(LcpInstallJournalTest, NewReadingStateAfterInterruptionBlocksRecovery) {
  LcpInstallJournal journal;
  stage(journal);
  fake::failWritePath = std::string(BOOK) + ".key";
  fake::writesUntilFailure = 0;
  EXPECT_FALSE(journal.commit());
  noReadingState = false;
  fake::failWritePath.clear();
  fake::writesUntilFailure = -1;
  reboot();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::RecoveryRequired);
  EXPECT_EQ(fake::files.at(BOOK)->bytes, BOOK_BYTES);
  EXPECT_FALSE(fake::files.count(std::string(BOOK) + ".key"));
}

TEST_F(LcpInstallJournalTest, UncertainSingleFilePublicationKeepsBothJournalsGated) {
  LcpInstallJournal journal;
  stage(journal);
  fake::failWritePath = BOOK;
  fake::writesUntilFailure = 0;
  fake::failRemove.insert(BOOK);
  EXPECT_FALSE(journal.commit());
  ASSERT_TRUE(lcp_test_nvs::records.count("xplcp"));
  ASSERT_TRUE(lcp_test_nvs::records.count("xptxn"));
  transferadmission::clearAfterRecovery();
  fake::failWritePath.clear();
  fake::writesUntilFailure = -1;
  EXPECT_EQ(ProtectedFileReplacement::recover(invalidateBookDerivedCache, isPathDefinitelyAbsent),
            ProtectedFileReplacement::RecoveryResult::RecoveryRequired);
  EXPECT_TRUE(lcp_test_nvs::records.count("xplcp"));
  EXPECT_TRUE(lcp_test_nvs::records.count("xptxn"));
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "other book progress");
}

TEST_F(LcpInstallJournalTest, ChangedPrivateStageAfterInterruptionIsNeverPublished) {
  LcpInstallJournal journal;
  stage(journal);
  const auto privateBook = journal.stagedBook();
  fake::failWritePath = BOOK;
  fake::writesUntilFailure = 0;
  EXPECT_FALSE(journal.commit());
  fake::files.at(privateBook)->bytes = "modified private stage";
  fake::failWritePath.clear();
  fake::writesUntilFailure = -1;
  reboot();
  EXPECT_EQ(LcpInstallJournal::recover(), LcpInstallJournal::Recovery::RecoveryRequired);
  EXPECT_FALSE(fake::files.count(BOOK));
  EXPECT_FALSE(fake::files.count(std::string(BOOK) + ".key"));
  EXPECT_EQ(fake::files.at(privateBook)->bytes, "modified private stage");
}
}  // namespace
