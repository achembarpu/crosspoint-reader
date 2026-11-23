#include <HalStorage.h>
#include <gtest/gtest.h>
#include <nvs.h>

#include "BundleStaging.h"
#include "EpubSignature.h"
#include "PluginBundleInstall.h"
#include "ProtectedFileReplacement.h"
#include "SafeDownloadFile.h"

bool invalidateBookDerivedCache(const std::string&) { return true; }
bool isPathDefinitelyAbsent(const std::string& path) { return !fake::files.count(path); }
bool bookStateDefinitelyAbsent(const std::string& path) {
  return !fake::files.count(path) && !fake::files.count("/.crosspoint/epub_42/progress.bin");
}
bool bookStateDefinitelyAbsentExceptBook(const std::string& path) {
  return fake::files.count(path) && !fake::files.count("/.crosspoint/epub_42/progress.bin");
}

namespace {
constexpr const char* DEST = "/books/book.epub";
constexpr const char* PROGRESS = "/.crosspoint/epub_42/progress.bin";
constexpr const char* LINKS = "/.crosspoint/epub_42/links.bin";
constexpr const char* STATE_TMP = "/.crosspoint/epub_42/progress.bin.tmp";
using Tx = ProtectedFileReplacement;
std::string pathEnding(const std::string& suffix) {
  for (const auto& entry : fake::files) {
    const auto& path = entry.first;
    if (path.size() >= suffix.size() && path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0)
      return path;
  }
  return std::string(fake::dir) + "/missing" + suffix;
}
std::string stagePath() { return pathEnding(".PRT"); }
std::string backupPath() { return pathEnding(".BAK"); }
std::string markerPath() { return pathEnding(".MET"); }
bool invalidateOk = true;
int invalidations = 0;
bool invalidate(const std::string&) {
  ++invalidations;
  return invalidateOk;
}
bool checkAbsent(const std::string& path) { return fake::files.count(path) == 0; }
class ProtectedFileReplacementTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake_nvs::reset();
    transferadmission::clearAfterRecovery();
    invalidateOk = true;
    invalidations = 0;
    fake::add(DEST, std::string(9000, 'o'));
    fake::add(PROGRESS, "saved progress");
    fake::add(LINKS, "saved links");
    fake::add(STATE_TMP, "unfinished progress");
  }
  void stage(Tx& tx) {
    ASSERT_EQ(tx.begin(DEST, true), Tx::BeginResult::Ready);
    const uint8_t data[] = {'n', 'e', 'w'};
    ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  }
  void stateIntact() {
    EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "saved progress");
    EXPECT_EQ(fake::files.at(LINKS)->bytes, "saved links");
    EXPECT_EQ(fake::files.at(STATE_TMP)->bytes, "unfinished progress");
  }
};

TEST_F(ProtectedFileReplacementTest, BundleRetryKeepsInterruptedAndUserFiles) {
  fake::add("/.crosspoint/.bundle-stage-0", "", true);
  fake::add("/.crosspoint/.bundle-stage-0/0", "interrupted download");
  fake::add("/plugins/plugin.js.new", "user file");
  {
    BundleStaging staging;
    ASSERT_TRUE(staging.begin());
    const auto path = staging.next();
    EXPECT_EQ(path, "/.crosspoint/.bundle-stage-1/0");
    fake::add(path, "current attempt");
  }
  EXPECT_EQ(fake::files.at("/.crosspoint/.bundle-stage-0/0")->bytes, "interrupted download");
  EXPECT_EQ(fake::files.at("/plugins/plugin.js.new")->bytes, "user file");
  EXPECT_FALSE(fake::files.count("/.crosspoint/.bundle-stage-1/0"));
  EXPECT_FALSE(fake::files.count("/.crosspoint/.bundle-stage-1"));

  {
    BundleStaging staging;
    ASSERT_TRUE(staging.begin());
    fake::add(staging.next(), "recovery copy");
    transferadmission::setRecoveryRequired();
  }
  EXPECT_EQ(fake::files.at("/.crosspoint/.bundle-stage-1/0")->bytes, "recovery copy");
  transferadmission::clearAfterRecovery();
  {
    BundleStaging staging;
    ASSERT_TRUE(staging.begin());
    fake::add(staging.next(), "unreadable journal");
    fake_nvs::failOpen = true;
  }
  fake_nvs::failOpen = false;
  EXPECT_EQ(fake::files.at("/.crosspoint/.bundle-stage-2/0")->bytes, "unreadable journal");
  int owner = 0;
  ASSERT_TRUE(transferadmission::tryReserve(&owner));
  {
    BundleStaging staging;
    ASSERT_TRUE(staging.begin());
    fake::add(staging.next(), "completed stage");
  }
  EXPECT_FALSE(fake::files.count("/.crosspoint/.bundle-stage-3/0"));
  EXPECT_TRUE(transferadmission::isBusy());
  transferadmission::releaseReservation(&owner);
}

TEST_F(ProtectedFileReplacementTest, BundleCleanupRetainsPendingReplacementDestination) {
  std::string destination;
  {
    BundleStaging staging;
    ASSERT_TRUE(staging.begin());
    destination = staging.next();
    Tx tx;
    ASSERT_EQ(tx.begin(destination, false, checkAbsent), Tx::BeginResult::Ready);
    const std::string data(9000, 'n');
    ASSERT_EQ(tx.stagedFile().write(reinterpret_cast<const uint8_t*>(data.data()), data.size()), data.size());
    fake::failWritePath = destination;
    fake::writesUntilFailure = 1;
    fake::failRemove.insert(destination);
    ASSERT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
    ASSERT_TRUE(Tx::hasPending());
    // The destructor must consult the journal, not merely rely on the
    // admission flag or the simulated remove error to protect this file.
    ASSERT_FALSE(transferadmission::needsRecovery());
    fake::failRemove.erase(destination);
    fake::failWritePath.clear();
  }
  ASSERT_TRUE(fake::files.count(destination));
  EXPECT_EQ(fake::files.at(destination)->bytes, std::string(4096, 'n'));
  EXPECT_TRUE(Tx::hasPending());
}
TEST_F(ProtectedFileReplacementTest, FreshPluginInstallIsQuarantinedUntilComplete) {
  const std::string dir = "/plugins/fresh";
  fake::add("/staged-plugin", "plugin source");
  {
    PluginBundleInstall install;
    ASSERT_TRUE(install.begin(dir));
    EXPECT_TRUE(fake::files.count(dir + "/.installing"));
    EXPECT_FALSE(install.publish("/staged-plugin", dir + "/.INSTALLING"));
    ASSERT_TRUE(install.publish("/staged-plugin", dir + "/plugin.js"));
    EXPECT_TRUE(fake::files.count(dir + "/.installing"));
    ASSERT_TRUE(install.finish());
  }
  EXPECT_FALSE(fake::files.count(dir + "/.installing"));
  EXPECT_EQ(fake::files.at(dir + "/plugin.js")->bytes, "plugin source");
}

TEST_F(ProtectedFileReplacementTest, ExistingPluginDirectoryAndMarkerAreNeverChanged) {
  const std::string dir = "/plugins/existing";
  fake::add(dir, "", true);
  fake::add(dir + "/.installing", "user marker");
  fake::add(dir + "/token.json", "user token");
  {
    PluginBundleInstall install;
    EXPECT_FALSE(install.begin(dir));
  }
  EXPECT_EQ(fake::files.at(dir + "/.installing")->bytes, "user marker");
  EXPECT_EQ(fake::files.at(dir + "/token.json")->bytes, "user token");
}

TEST_F(ProtectedFileReplacementTest, FreshPluginCannotShadowDirectoryInAnotherRoot) {
  fake::add("/plugins", "", true);
  fake::add("/.crosspoint/plugins", "", true);
  fake::add("/plugins/first", "", true);
  fake::add("/plugins/first/config.json", "existing settings");
  fake::add("/.crosspoint/plugins/second", "", true);
  fake::add("/.crosspoint/plugins/second/.installing", "interrupted install");
  {
    PluginBundleInstall install;
    EXPECT_FALSE(install.begin("/.crosspoint/plugins/first"));
  }
  {
    PluginBundleInstall install;
    EXPECT_FALSE(install.begin("/plugins/second"));
  }
  EXPECT_EQ(fake::files.at("/plugins/first/config.json")->bytes, "existing settings");
  EXPECT_EQ(fake::files.at("/.crosspoint/plugins/second/.installing")->bytes, "interrupted install");
  EXPECT_FALSE(fake::files.count("/.crosspoint/plugins/first"));
  EXPECT_FALSE(fake::files.count("/plugins/second"));
}

TEST_F(ProtectedFileReplacementTest, InterruptedPluginInstallRetainsQuarantine) {
  const std::string dir = "/plugins/interrupted";
  fake::add("/staged-plugin", "plugin source");
  {
    PluginBundleInstall install;
    ASSERT_TRUE(install.begin(dir));
    ASSERT_TRUE(install.publish("/staged-plugin", dir + "/plugin.js"));
    EXPECT_FALSE(install.publish("/missing-stage", dir + "/device.json"));
  }
  EXPECT_EQ(fake::files.at(dir + "/.installing")->bytes, "installing");
  EXPECT_EQ(fake::files.at(dir + "/plugin.js")->bytes, "plugin source");
}

TEST_F(ProtectedFileReplacementTest, PluginInstallerDoesNotRemoveChangedMarker) {
  const std::string dir = "/plugins/changed-marker";
  {
    PluginBundleInstall install;
    ASSERT_TRUE(install.begin(dir));
    fake::files.at(dir + "/.installing")->bytes = "other marker";
    EXPECT_FALSE(install.finish());
  }
  EXPECT_EQ(fake::files.at(dir + "/.installing")->bytes, "other marker");
}

TEST_F(ProtectedFileReplacementTest, NormalReplacementPreservesState) {
  Tx tx;
  stage(tx);
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::Installed);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::NoPending);
  stateIntact();
}

TEST_F(ProtectedFileReplacementTest, IdenticalWebUploadKeepsOriginalAndSkipsInvalidation) {
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, true), Tx::BeginResult::Ready);
  const auto original = fake::files.at(DEST);
  const auto bytes = original->bytes;
  ASSERT_EQ(tx.stagedFile().write(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), bytes.size());
  EXPECT_EQ(tx.finishWebTransfer(invalidate, checkAbsent), Tx::Result::Unchanged);
  EXPECT_EQ(fake::files.at(DEST), original);
  EXPECT_EQ(invalidations, 0);
  EXPECT_FALSE(Tx::hasPending());
  stateIntact();
}

TEST_F(ProtectedFileReplacementTest, ChangedWebUploadConflictsWithSavedStateEvenAtAnAbsentPath) {
  Tx tx;
  stage(tx);
  EXPECT_EQ(tx.finishWebTransfer(invalidate, checkAbsent), Tx::Result::StateConflict);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  EXPECT_FALSE(Tx::hasPending());
  stateIntact();

  fake::files.erase(DEST);
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t bytes[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(bytes, sizeof(bytes)), sizeof(bytes));
  EXPECT_EQ(tx.finishWebTransfer(invalidate, checkAbsent), Tx::Result::StateConflict);
  EXPECT_FALSE(fake::files.count(DEST));
  EXPECT_FALSE(Tx::hasPending());
  EXPECT_EQ(invalidations, 0);
  stateIntact();
}

TEST_F(ProtectedFileReplacementTest, GuardedReplacementNeverRollsBackOverOfflineReadingState) {
  fake::files.erase(PROGRESS);
  Tx tx;
  stage(tx);
  fake_nvs::commitsUntilFailure = 1;  // Publishing succeeds, writing Committed fails.
  ASSERT_EQ(tx.finishWebTransfer(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
  fake_nvs::commitsUntilFailure = -1;
  ASSERT_EQ(fake::files.at(DEST)->bytes, "new");
  const int before = invalidations;
  fake::add(PROGRESS, "position in the new book");
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(invalidations, before);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "position in the new book");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  fake::files.erase(PROGRESS);
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
}

TEST_F(ProtectedFileReplacementTest, GuardedRecoveryDoesNotInvalidateAnUntouchedOriginal) {
  fake::files.erase(PROGRESS);
  Tx tx;
  stage(tx);
  invalidateOk = false;
  ASSERT_EQ(tx.finishWebTransfer(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
  ASSERT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  fake::add(PROGRESS, "position in the original book");
  const int before = invalidations;
  // The firmware can clear the journal without requiring another invalidation.
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(invalidations, before);
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "position in the original book");
}

TEST_F(ProtectedFileReplacementTest, NewBookRechecksReadingStateBeforePublication) {
  fake::files.erase(DEST);
  fake::files.erase(PROGRESS);
  SafeDownloadFile download;
  ASSERT_TRUE(download.begin(DEST, true, bookStateDefinitelyAbsent));
  const uint8_t bytes[] = {'n', 'e', 'w'};
  ASSERT_EQ(download.file().write(bytes, sizeof(bytes)), sizeof(bytes));
  fake::add(PROGRESS, "state created while downloading");
  EXPECT_FALSE(download.finish());
  EXPECT_FALSE(fake::files.count(DEST));
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "state created while downloading");
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::NoPending);
  EXPECT_FALSE(transferadmission::isBusy());
}

// Layout mirrors the persisted journal so upgrade and unknown-policy behavior
// are tested against actual serialized NVS bytes, including checksum validation.
struct JournalDigest {
  uint64_t size;
  uint32_t crc;
};
struct JournalLayout {
  uint32_t magic, phase, nonce[4], flags;
  JournalDigest stage, backup;
  char destination[512];
  uint32_t checksum;
};
void rewriteJournal(uint32_t magic, uint32_t flags) {
  ASSERT_EQ(fake_nvs::committed.size(), sizeof(JournalLayout));
  JournalLayout record;
  memcpy(&record, fake_nvs::committed.data(), sizeof(record));
  record.magic = magic;
  record.flags = flags;
  uint32_t crc = 0xffffffffu;
  const auto* bytes = reinterpret_cast<const uint8_t*>(&record);
  for (size_t i = 0; i < offsetof(JournalLayout, checksum); ++i) {
    crc ^= bytes[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
  }
  record.checksum = crc ^ 0xffffffffu;
  memcpy(fake_nvs::committed.data(), &record, sizeof(record));
}

TEST_F(ProtectedFileReplacementTest, InterruptedGuardedBookChecksStateBeforePublication) {
  fake::files.erase(DEST);
  fake::files.erase(PROGRESS);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  invalidateOk = false;
  ASSERT_EQ(tx.finish(invalidate, checkAbsent, nullptr, nullptr, bookStateDefinitelyAbsent),
            Tx::Result::RecoveryRequired);
  invalidateOk = true;
  fake::add(PROGRESS, "late progress");
  const int before = invalidations;
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(invalidations, before);
  EXPECT_FALSE(fake::files.count(DEST));
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "late progress");
  fake::files.erase(PROGRESS);
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
}

TEST_F(ProtectedFileReplacementTest, CompleteOrPartialGuardedBookRemainsGatedAfterCrash) {
  fake::files.erase(DEST);
  fake::files.erase(PROGRESS);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  fake_nvs::commitsUntilFailure = 1;  // Publishing succeeds; Committed fails.
  ASSERT_EQ(tx.finish(invalidate, checkAbsent, nullptr, nullptr, bookStateDefinitelyAbsent),
            Tx::Result::RecoveryRequired);
  fake_nvs::commitsUntilFailure = -1;
  ASSERT_EQ(fake::files.at(DEST)->bytes, "new");
  fake::add(PROGRESS, "late progress");
  const int before = invalidations;
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(invalidations, before);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  fake::files.erase(PROGRESS);
  fake::files.at(DEST)->bytes = "partial";
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "partial");
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  fake::files.at(DEST)->bytes = "new";
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
}

TEST_F(ProtectedFileReplacementTest, CommittedGuardedBookPreservesLaterStateDuringCleanup) {
  fake::files.erase(DEST);
  fake::files.erase(PROGRESS);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  fake_nvs::commitsUntilFailure = 2;  // Publishing and Committed; clearing fails.
  ASSERT_EQ(tx.finish(invalidate, checkAbsent, nullptr, nullptr, bookStateDefinitelyAbsent),
            Tx::Result::InstalledCleanupPending);
  fake_nvs::commitsUntilFailure = -1;
  fake::add(PROGRESS, "later progress");
  const int before = invalidations;
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(invalidations, before);
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "later progress");
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
}

TEST_F(ProtectedFileReplacementTest, LegacyNewBookJournalUsesConservativeStateGuard) {
  fake::files.erase(DEST);
  fake::files.erase(PROGRESS);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  invalidateOk = false;
  ASSERT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
  invalidateOk = true;
  rewriteJournal(0x31524658, 0);  // XFR1 had no persisted policy.
  fake::add(PROGRESS, "legacy progress");
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_FALSE(fake::files.count(DEST));
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "legacy progress");
  fake::files.erase(PROGRESS);
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
}

TEST_F(ProtectedFileReplacementTest, UnknownJournalPolicyFailsClosed) {
  fake::files.erase(DEST);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  rewriteJournal(0x32524658, 4);  // Unsupported XFR2 policy bit.
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_FALSE(fake::files.count(DEST));
}

TEST_F(ProtectedFileReplacementTest, AbsentOnlySidecarPreservesExistingOrLateCreatedFile) {
  const std::string sidecar = std::string(DEST) + ".meta.json";
  fake::add(sidecar, "existing metadata");
  {
    SafeDownloadFile output;
    EXPECT_FALSE(output.begin(sidecar, true));
  }
  EXPECT_EQ(fake::files.at(sidecar)->bytes, "existing metadata");
  fake::files.erase(sidecar);
  {
    SafeDownloadFile output;
    ASSERT_TRUE(output.begin(sidecar, true));
    const uint8_t bytes[] = {'n', 'e', 'w'};
    ASSERT_EQ(output.file().write(bytes, sizeof(bytes)), sizeof(bytes));
    fake::add(sidecar, "concurrent metadata");
    EXPECT_FALSE(output.finish());
  }
  EXPECT_EQ(fake::files.at(sidecar)->bytes, "concurrent metadata");
}

TEST_F(ProtectedFileReplacementTest, DownloadAbortAndRangeRestartKeepOldBookUntilComplete) {
  fake::add(std::string(DEST) + ".part", "unrelated user file");
  {
    SafeDownloadFile download;
    ASSERT_TRUE(download.begin(DEST));
    const uint8_t partial[] = {'o', 'l', 'd'};
    ASSERT_EQ(download.file().write(partial, sizeof(partial)), sizeof(partial));
    ASSERT_TRUE(download.rewind());
    const uint8_t replacement[] = {'n', 'e', 'w'};
    ASSERT_EQ(download.file().write(replacement, sizeof(replacement)), sizeof(replacement));
    EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  }
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  EXPECT_EQ(fake::files.at(std::string(DEST) + ".part")->bytes, "unrelated user file");
  EXPECT_FALSE(transferadmission::isBusy());
  stateIntact();
  SafeDownloadFile download;
  ASSERT_TRUE(download.begin(DEST));
  const uint8_t body[] = {'n', 'e', 'w'};
  ASSERT_EQ(download.file().write(body, sizeof(body)), sizeof(body));
  ASSERT_TRUE(download.finish());
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  EXPECT_EQ(fake::files.at(std::string(DEST) + ".part")->bytes, "unrelated user file");
  stateIntact();
}

TEST_F(ProtectedFileReplacementTest, RejectedDownloadAndStagingFailureKeepBookAndReadingState) {
  {
    SafeDownloadFile download;
    ASSERT_TRUE(download.begin(DEST));
    const uint8_t html[] = {'<', 'h', 't', 'm', 'l', '>'};
    EpubSignature signature;
    signature.add(html, 2);
    signature.add(html + 2, sizeof(html) - 2);
    ASSERT_EQ(download.file().write(html, sizeof(html)), sizeof(html));
    EXPECT_FALSE(signature.valid());
    // The caller rejects before finish; destruction abandons the private stage.
  }
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
  SafeDownloadFile download;
  ASSERT_TRUE(download.begin(DEST));
  const std::string stage = stagePath();
  fake::failWritePath = stage;
  fake::writesUntilFailure = 0;
  const uint8_t zip[] = {'P', 'K', 3, 4};
  ASSERT_EQ(download.file().write(zip, sizeof(zip)), 0u);
  download.abort();
  EXPECT_FALSE(transferadmission::isBusy());
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
}

TEST_F(ProtectedFileReplacementTest, PublishingDownloadedFilePreservesSourceAndRejectsAliases) {
  const std::string staged = std::string(DEST) + ".new";
  fake::files[staged] = fake::files.at(DEST);  // A failed FAT rename can alias chains.
  EXPECT_FALSE(SafeDownloadFile::publishFile(staged, DEST));
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  fake::files.erase(staged);
  fake::add(staged, "new bundle");
  fake::failReadPath = staged;
  fake::readsUntilFailure = 0;
  EXPECT_FALSE(SafeDownloadFile::publishFile(staged, DEST));
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  EXPECT_EQ(fake::files.at(staged)->bytes, "new bundle");
  fake::failReadPath.clear();
  EXPECT_TRUE(SafeDownloadFile::publishFile(staged, DEST));
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new bundle");
  EXPECT_EQ(fake::files.at(staged)->bytes, "new bundle");
  stateIntact();
}

TEST_F(ProtectedFileReplacementTest, FontValidatorRunsBeforePublicationAndFailedValidationKeepsOriginal) {
  const auto validate = [](const char* path, void* context) {
    return fake::files.at(path)->bytes == *static_cast<std::string*>(context);
  };
  std::string expected = "valid font";
  {
    SafeDownloadFile download;
    ASSERT_TRUE(download.begin(DEST));
    const uint8_t bytes[] = {'b', 'a', 'd'};
    ASSERT_EQ(download.file().write(bytes, sizeof(bytes)), sizeof(bytes));
    EXPECT_FALSE(download.validate(validate, &expected));
  }
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
  SafeDownloadFile download;
  ASSERT_TRUE(download.begin(DEST));
  ASSERT_EQ(download.file().write(reinterpret_cast<const uint8_t*>(expected.data()), expected.size()), expected.size());
  ASSERT_TRUE(download.validate(validate, &expected));
  ASSERT_TRUE(download.finish());
  EXPECT_EQ(fake::files.at(DEST)->bytes, expected);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, DownloadPublicationReportsProgressAndPreservesReadingState) {
  SafeDownloadFile download;
  ASSERT_TRUE(download.begin(DEST));
  const std::string body(9000, 'n');
  ASSERT_EQ(download.file().write(reinterpret_cast<const uint8_t*>(body.data()), body.size()), body.size());
  size_t calls = 0;
  ASSERT_TRUE(download.finish([](void* context) { ++*static_cast<size_t*>(context); }, &calls));
  EXPECT_GE(calls, 6u);
  EXPECT_EQ(fake::files.at(DEST)->bytes, body);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, RejectsChangedPathSpellingBeforePublicationAndRecovery) {
  Tx tx;
  fake::exactPath = false;
  EXPECT_EQ(tx.begin(DEST, true), Tx::BeginResult::NotStarted);
  fake::exactPath = true;
  stage(tx);
  fake::failWritePath = DEST;
  fake::writesUntilFailure = 0;
  ASSERT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  fake::failWritePath.clear();
  fake::exactPath = false;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  fake::exactPath = true;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedStagedCloseDoesNotMutateOriginal) {
  Tx tx;
  stage(tx);
  fake::failClose.insert(stagePath());
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::NotInstalled);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  fake::failClose.clear();
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::NoPending);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, BackupWriteFailureKeepsOriginal) {
  Tx tx;
  stage(tx);
  fake::failWritePath = stagePath().substr(0, stagePath().rfind('/') + 1) + "OLD.BAK";
  fake::writesUntilFailure = 0;
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::NotInstalled);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  fake::failWritePath.clear();
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::NoPending);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedPreparingCleanupRequiresRecovery) {
  Tx tx;
  stage(tx);
  fake::failWritePath = stagePath().substr(0, stagePath().rfind('/') + 1) + "OLD.BAK";
  fake::writesUntilFailure = 0;
  fake_nvs::failCommit = true;
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  fake_nvs::failCommit = false;
  fake::failWritePath.clear();
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::Recovered);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, InvalidatingFailureIsRecoveredByRollback) {
  Tx tx;
  stage(tx);
  invalidateOk = false;
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  invalidateOk = true;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, PartialPublicationPreservesBothCopiesAndGatesRecovery) {
  Tx tx;
  stage(tx);
  fake::failWritePath = DEST;
  fake::writesUntilFailure = 0;
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  fake::failWritePath.clear();
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, DifferentCardDoesNotMutateFilesDuringPublication) {
  Tx tx;
  stage(tx);
  fake::failWritePath = DEST;
  fake::writesUntilFailure = 0;
  ASSERT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  const auto record = fake::files.at(markerPath())->bytes;
  fake::files.at(markerPath())->bytes = "different card";
  fake::failWritePath.clear();
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "");
  fake::files.at(markerPath())->bytes = record;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, CorruptBackupNeverOverwritesDestination) {
  Tx tx;
  stage(tx);
  invalidateOk = false;
  ASSERT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  fake::files.at(backupPath())->bytes = "corrupt";
  invalidateOk = true;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, CorruptNvsNeverMutatesBook) {
  Tx tx;
  stage(tx);
  fake_nvs::committed[3] ^= 1;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, CorruptNvsCanBeDiscardedWithoutChangingRecoveryFiles) {
  Tx tx;
  stage(tx);
  invalidateOk = false;
  ASSERT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  const auto info = pathEnding(".TXT");
  ASSERT_TRUE(fake::files.count(info));
  const auto description = fake::files.at(info)->bytes;
  EXPECT_NE(description.find("Destination: /books/book.epub"), std::string::npos);
  EXPECT_NE(description.find("NEW.PRT: 3 bytes"), std::string::npos);
  EXPECT_NE(description.find("OLD.BAK: 9000 bytes"), std::string::npos);
  const auto old = fake::files.at(backupPath())->bytes;
  const auto staged = fake::files.at(stagePath())->bytes;
  fake_nvs::committed[3] ^= 1;
  std::string destination, directory;
  EXPECT_FALSE(Tx::pendingInfo(destination, directory));
  fake_nvs::failCommit = true;
  EXPECT_FALSE(Tx::discardPendingRecord());
  EXPECT_EQ(fake::files.at(backupPath())->bytes, old);
  EXPECT_EQ(fake::files.at(stagePath())->bytes, staged);
  EXPECT_EQ(fake::files.at(info)->bytes, description);
  fake_nvs::failCommit = false;
  EXPECT_TRUE(Tx::discardPendingRecord());
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::NoPending);
  EXPECT_EQ(fake::files.at(backupPath())->bytes, old);
  EXPECT_EQ(fake::files.at(stagePath())->bytes, staged);
  EXPECT_EQ(fake::files.at(info)->bytes, description);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedRecoveryManifestNeverChangesDestination) {
  Tx tx;
  stage(tx);
  fake::failWritePath = stagePath().substr(0, stagePath().rfind('/') + 1) + "INFO.TXT";
  fake::writesUntilFailure = 0;
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::NotInstalled);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  fake::failWritePath.clear();
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::NoPending);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, NvsUnavailableRejectsReplacement) {
  fake_nvs::failOpen = true;
  Tx tx;
  EXPECT_EQ(tx.begin(DEST, true), Tx::BeginResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, InterruptedPreparingWithMissingCardRecordLeavesBook) {
  Tx tx;
  stage(tx);
  fake::files.erase(markerPath());
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedCleanupLeaksBackupWithoutBlockingReading) {
  Tx tx;
  stage(tx);
  // Fail all backup removals; publication has already been verified.
  fake::failRemove.insert(stagePath().substr(0, stagePath().rfind('/') + 1) + "OLD.BAK");
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::Installed);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::NoPending);
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedPublishRecordCommitLeavesOldFileRecoverable) {
  Tx tx;
  stage(tx);
  fake_nvs::commitsUntilFailure = 0;
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  fake_nvs::commitsUntilFailure = -1;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, ChangedOrUnreadableDestinationNeverRollsBack) {
  Tx tx;
  stage(tx);
  invalidateOk = false;
  ASSERT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  invalidateOk = true;
  const int before = invalidations;
  fake::files.at(DEST)->bytes = "user edited while offline";
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(invalidations, before);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "user edited while offline");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  fake::failReadPath = DEST;
  fake::readsUntilFailure = 0;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(invalidations, before);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "user edited while offline");
  fake::failReadPath.clear();
  stateIntact();
}

TEST_F(ProtectedFileReplacementTest, CrcCollisionCannotAuthorizeOverwritingChangedDestination) {
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, true), Tx::BeginResult::Ready);
  const uint8_t staged[] = {0x8a, 0xcf, 0x10, 0xdf, 0x63, 0xdb, 0x0d, 0x05};
  const uint8_t foreign[] = {0x3b, 0x43, 0xda, 0x72, 0xe9, 0xf0, 0x9e, 0xd1};  // Same CRC32.
  ASSERT_EQ(tx.stagedFile().write(staged, sizeof(staged)), sizeof(staged));
  fake_nvs::commitsUntilFailure = 1;
  ASSERT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  fake_nvs::commitsUntilFailure = -1;
  fake::files.at(DEST)->bytes.assign(reinterpret_cast<const char*>(foreign), sizeof(foreign));
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(reinterpret_cast<const char*>(foreign), sizeof(foreign)));
  EXPECT_EQ(fake::files.at(stagePath())->bytes, std::string(reinterpret_cast<const char*>(staged), sizeof(staged)));
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
}

TEST_F(ProtectedFileReplacementTest, FailedCommitRecordRollsBackPublishedData) {
  Tx tx;
  stage(tx);
  fake_nvs::commitsUntilFailure = 1;
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  fake_nvs::commitsUntilFailure = -1;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedClearingCommittedRecordCompletesOnRestart) {
  Tx tx;
  stage(tx);
  fake_nvs::commitsUntilFailure = 2;
  EXPECT_EQ(tx.finish(invalidate), Tx::Result::InstalledCleanupPending);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  fake_nvs::commitsUntilFailure = -1;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedRollbackPreservesPartialDestinationAndBackups) {
  Tx tx;
  stage(tx);
  // Publish the new file, then interrupt before the Committed record.
  fake_nvs::commitsUntilFailure = 1;
  ASSERT_EQ(tx.finish(invalidate), Tx::Result::RecoveryRequired);
  fake_nvs::commitsUntilFailure = -1;
  ASSERT_EQ(fake::files.at(DEST)->bytes, "new");
  // The recovery recognizes it and starts copying the old backup; fail only
  // after one full block has actually been restored.
  fake::failWritePath = DEST;
  fake::writesUntilFailure = 1;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(4096, 'o'));
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  fake::failWritePath.clear();
  const int before = invalidations;
  EXPECT_EQ(Tx::recover(invalidate), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(invalidations, before);
  EXPECT_EQ(fake::files.at(DEST)->bytes, std::string(4096, 'o'));
  EXPECT_EQ(fake::files.at(backupPath())->bytes, std::string(9000, 'o'));
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, ASecondTransactionDoesNotTouchCleanupOrphans) {
  Tx tx;
  stage(tx);
  const auto orphan = stagePath().substr(0, stagePath().rfind('/') + 1) + "OLD.BAK";
  fake::failRemove.insert(orphan);
  ASSERT_EQ(tx.finish(invalidate), Tx::Result::Installed);
  ASSERT_EQ(fake::files.at(orphan)->bytes, std::string(9000, 'o'));
  Tx second;
  stage(second);
  ASSERT_EQ(second.finish(invalidate), Tx::Result::Installed);
  EXPECT_EQ(fake::files.at(orphan)->bytes, std::string(9000, 'o'));
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, NewFileRequiresProvenAbsenceAndPreservesOrphanedProgress) {
  fake::files.erase(DEST);
  Tx tx;
  EXPECT_EQ(tx.begin(DEST, false), Tx::BeginResult::NotStarted);
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  EXPECT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::Installed);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, NewTargetAppearanceNeverOverwritesOtherFile) {
  fake::files.erase(DEST);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  fake::add(DEST, "other book");
  EXPECT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "other book");
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedNewFilePublicationDiscardsOwnPartialCopy) {
  fake::files.erase(DEST);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const std::string data(5000, 'n');
  ASSERT_EQ(tx.stagedFile().write(reinterpret_cast<const uint8_t*>(data.data()), data.size()), data.size());
  fake::failWritePath = DEST;
  fake::writesUntilFailure = 1;
  EXPECT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::NotInstalled);
  EXPECT_FALSE(Storage.exists(DEST));
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::NoPending);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedNewFileRemovalRetainsUnknownContent) {
  fake::files.erase(DEST);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  fake::failWritePath = DEST;
  fake::writesUntilFailure = 0;
  fake::failRemove.insert(DEST);
  EXPECT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
  fake::files.at(DEST)->bytes = "external content";
  fake::failWritePath.clear();
  fake::failRemove.clear();
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::RecoveryRequired);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "external content");
  EXPECT_EQ(fake::files.at(stagePath())->bytes, "new");
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, NewFileRollbackSurvivesInterruptedCleanup) {
  fake::files.erase(DEST);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  fake::failWritePath = DEST;
  fake::writesUntilFailure = 0;
  fake_nvs::commitsUntilFailure = 2;  // Publishing and RolledBack commit; clearing fails.
  EXPECT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
  EXPECT_FALSE(Storage.exists(DEST));
  fake_nvs::commitsUntilFailure = -1;
  fake::failWritePath.clear();
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
  EXPECT_FALSE(Storage.exists(DEST));
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::NoPending);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, FailedNewFileRecoveryDoesNotLeavePartialDestination) {
  fake::files.erase(DEST);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  invalidateOk = false;
  EXPECT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
  invalidateOk = true;
  fake::failWritePath = DEST;
  fake::writesUntilFailure = 0;
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
  EXPECT_FALSE(Storage.exists(DEST));
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::NoPending);
  stateIntact();
}
TEST_F(ProtectedFileReplacementTest, InterruptedNewUploadFinishesFromVerifiedStage) {
  fake::files.erase(DEST);
  Tx tx;
  ASSERT_EQ(tx.begin(DEST, false, checkAbsent), Tx::BeginResult::Ready);
  const uint8_t data[] = {'n', 'e', 'w'};
  ASSERT_EQ(tx.stagedFile().write(data, sizeof(data)), sizeof(data));
  invalidateOk = false;
  EXPECT_EQ(tx.finish(invalidate, checkAbsent), Tx::Result::RecoveryRequired);
  EXPECT_FALSE(Storage.exists(DEST));
  invalidateOk = true;
  EXPECT_EQ(Tx::recover(invalidate, checkAbsent), Tx::RecoveryResult::Recovered);
  EXPECT_EQ(fake::files.at(DEST)->bytes, "new");
  stateIntact();
}
}  // namespace
