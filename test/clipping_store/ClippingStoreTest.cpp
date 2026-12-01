#include <ClippingStore.h>
#include <HalStorage.h>
#include <gtest/gtest.h>
#include "clippings/ClippingTransaction.h"

#include <algorithm>

namespace {
using Result = ClippingStore::AddResult;
Result add(ClippingStore& store, const std::string& text = "one", const char* title = "Chapter") {
  return store.addClipping(0, 0, 0, 1, 0, 0, 1, title, 0, text, 1, 0, 3);
}
std::string storePath() {
  for (const auto& [path, node] : fake::files)
    if (path.ends_with(".bin")) return path;
  return "";
}
std::string legacyText(const size_t length) {
  std::string text(length, 'a');
  for (size_t i = 0; i < length; ++i) text[i] = static_cast<char>('a' + i % 23);
  return text;
}
void writeLegacyStore(const std::string& path, size_t textLength, uint8_t version = 1) {
  auto& bytes = fake::files.at(path)->bytes;
  bytes.clear();
  const auto pod = [&bytes](auto value) {
    const auto* begin = reinterpret_cast<const uint8_t*>(&value);
    bytes.insert(bytes.end(), begin, begin + sizeof(value));
  };
  const auto string = [&bytes, &pod](const std::string& value) {
    pod(static_cast<uint32_t>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
  };
  pod(version);
  pod(uint16_t{2});
  string("Book");
  string("Author");
  string("/book.epub");
  const auto record = [&bytes, &pod, version](const std::string& text) {
    for (int i = 0; i < 8; ++i) pod(uint16_t{0});
    pod(uint32_t{0});
    if (version >= 3) pod(uint32_t{0});
    if (version >= 4) {
      pod(uint32_t{UINT32_MAX});
      pod(uint32_t{UINT32_MAX});
      pod(uint64_t{0});
      pod(bool{true});
      bytes.insert(bytes.end(), 65, 0);
    }
    bytes.insert(bytes.end(), CLIPPING_CHAPTER_TITLE_MAX, 0);
    if (version == 1) pod(static_cast<uint32_t>(text.size()));
    else pod(static_cast<uint16_t>(text.size()));
    bytes.insert(bytes.end(), text.begin(), text.end());
  };
  record(legacyText(textLength));
  record("normal");
}
}  // namespace

TEST(ClippingStore, FailedLoadCannotPublishOrOverwriteValidPrefix) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  ASSERT_EQ(add(store, "two"), Result::Added);
  store.unload();
  auto& bytes = fake::files.at(storePath())->bytes;
  bytes.pop_back();
  const auto damaged = bytes;
  EXPECT_FALSE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  EXPECT_EQ(store.clippingCount(), 0u);
  EXPECT_EQ(add(store), Result::SaveFailed);
  EXPECT_FALSE(store.saveToFile());
  EXPECT_FALSE(store.prepareSync());
  store.unload();
  EXPECT_EQ(bytes, damaged);
  ASSERT_TRUE(store.loadForBook("/other.epub", "Other", "", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  EXPECT_FALSE(store.loadForBook("/bad.txt", "", "", "unsupported"));
  EXPECT_EQ(store.clippingCount(), 0u);
  EXPECT_EQ(add(store), Result::SaveFailed);
}

TEST(ClippingStore, AllocationFailureKeepsOldIndexAndUnloadReleasesIt) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  for (int i = 0; i < 16; ++i) ASSERT_EQ(add(store), Result::Added);
  fake::failAlloc = 0;
  EXPECT_EQ(add(store), Result::SaveFailed);
  EXPECT_EQ(store.clippingCount(), 16u);
  std::string text;
  EXPECT_TRUE(store.readClippingText(3, text));
  EXPECT_EQ(text, "one");
  store.unload();
  EXPECT_EQ(store.clippingAt(0), nullptr);
  EXPECT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  EXPECT_EQ(store.clippingCount(), 16u);
}

TEST(ClippingStore, CountLimitAndHeaderLimitsRoundTrip) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  for (unsigned i = 0; i < CLIPPING_MAX_PER_BOOK - 1; ++i) ASSERT_EQ(add(store), Result::Added);
  store.unload();
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  EXPECT_EQ(add(store), Result::Added);
  EXPECT_EQ(add(store), Result::LimitReached);
  store.unload();
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  EXPECT_EQ(store.clippingCount(), CLIPPING_MAX_PER_BOOK);
  const auto original = fake::files.at(storePath())->bytes;
  store.unload();
  ASSERT_TRUE(store.loadForBook("/book.epub", std::string(4097, 'x'), "Author", "epub"));
  EXPECT_FALSE(store.removeClippingAt(0));
  store.unload();
  EXPECT_EQ(fake::files.at(storePath())->bytes, original);
}

TEST(ClippingStore, GrowthKeepsRecordsInPlaceAndDeletionRollsBackAcrossBlocks) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  const Clipping* first = nullptr;
  for (unsigned i = 0; i < 33; ++i) {
    Clipping clipping;
    snprintf(clipping.id, sizeof(clipping.id), "clip-%u", i);
    const std::string text = std::to_string(i);
    clipping.textLength = text.size();
    ASSERT_TRUE(store.applyRemote(clipping, text, false));
    if (i == 0) first = store.clippingAt(0);
    EXPECT_EQ(store.clippingAt(0), first);
  }
  const auto path = storePath();
  const auto original = fake::files.at(path)->bytes;
  // The journal succeeds; the store rewrite fails after records have shifted.
  fake::failWrite = 1;
  EXPECT_FALSE(store.removeClippingAt(15));
  ASSERT_EQ(store.clippingCount(), 33u);
  EXPECT_EQ(fake::files.at(path)->bytes, original);
  for (unsigned i = 0; i < 33; ++i) {
    std::string text;
    ASSERT_TRUE(store.readClippingText(i, text));
    EXPECT_EQ(text, std::to_string(i));
  }
  const Clipping removed = *store.clippingAt(15);
  fake::failWrite = 0;
  EXPECT_FALSE(store.applyRemote(removed, "", true));
  EXPECT_EQ(store.clippingCount(), 33u);
  ASSERT_TRUE(store.applyRemote(removed, "", true));
  ASSERT_TRUE(store.removeClippingAt(15));
  store.unload();
  // Fail partway through allocating blocks while loading, then retry.
  fake::failAlloc = 1;
  EXPECT_FALSE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  EXPECT_EQ(store.clippingCount(), 0u);
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(store.clippingCount(), 31u);
  for (unsigned i = 0; i < 31; ++i) {
    std::string text;
    ASSERT_TRUE(store.readClippingText(i, text));
    EXPECT_EQ(text, std::to_string(i < 15 ? i : i + 2));
  }
}

TEST(ClippingStore, OffsetAllocationFailureDoesNotCreateTempFile) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  const auto path = storePath();
  const auto original = fake::files.at(path)->bytes;
  fake::failAlloc = 0;
  EXPECT_EQ(add(store, "two"), Result::SaveFailed);
  EXPECT_EQ(store.clippingCount(), 1u);
  EXPECT_EQ(fake::files.at(path)->bytes, original);
  EXPECT_FALSE(Storage.exists((path + ".tmp").c_str()));
  EXPECT_EQ(add(store, "two"), Result::Added);
}

TEST(ClippingStore, ShortDeletionAppendRollsBackAndRetryCanSync) {
  for (const bool failedRollback : {false, true}) {
    fake::reset();
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store), Result::Added);
    ASSERT_EQ(add(store, "two"), Result::Added);
    ASSERT_TRUE(store.prepareSync());
    const std::string firstId = store.clippingAt(0)->id;
    const std::string secondId = store.clippingAt(1)->id;
    ASSERT_TRUE(store.removeClippingAt(0));
    const auto journalPath = storePath() + ".deleted";
    const auto original = fake::files.at(journalPath)->bytes;
    fake::shortWrite = 1;
    if (failedRollback) fake::failTruncate = 0;
    EXPECT_FALSE(store.removeClippingAt(0));
    ASSERT_EQ(store.clippingCount(), 1u);
    if (failedRollback) {
      EXPECT_EQ(fake::files.at(journalPath)->bytes.size(), original.size() + 1);
    } else {
      EXPECT_EQ(fake::files.at(journalPath)->bytes, original);
    }
    ASSERT_TRUE(store.removeClippingAt(0));
    store.unload();
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    uint32_t offset = 0;
    char id[65];
    ASSERT_TRUE(store.nextDeletion(offset, id));
    EXPECT_EQ(id, firstId);
    ASSERT_TRUE(store.nextDeletion(offset, id));
    EXPECT_EQ(id, secondId);
    ASSERT_TRUE(store.nextDeletion(offset, id));
    EXPECT_EQ(id[0], '\0');
    EXPECT_EQ(fake::files.at(journalPath)->bytes.size(), 130u);
    EXPECT_TRUE(store.finishDeletions());
  }
}

TEST(ClippingStore, InterruptedDeletionTailRecoversBeforeReading) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  ASSERT_TRUE(store.prepareSync());
  const std::string expectedId = store.clippingAt(0)->id;
  ASSERT_TRUE(store.removeClippingAt(0));
  const auto journalPath = storePath() + ".deleted";
  const auto original = fake::files.at(journalPath)->bytes;
  fake::files.at(journalPath)->bytes.push_back('x');
  store.unload();
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  uint32_t offset = 0;
  char id[65];
  fake::failTruncate = 0;
  EXPECT_FALSE(store.nextDeletion(offset, id));
  EXPECT_EQ(offset, 0u);
  ASSERT_TRUE(store.nextDeletion(offset, id));
  EXPECT_EQ(id, expectedId);
  EXPECT_EQ(fake::files.at(journalPath)->bytes, original);
  ASSERT_TRUE(store.nextDeletion(offset, id));
  EXPECT_EQ(id[0], '\0');
  ASSERT_TRUE(store.finishDeletions());
  fake::add(journalPath, "x");
  offset = 0;
  ASSERT_TRUE(store.nextDeletion(offset, id));
  EXPECT_EQ(id[0], '\0');
  EXPECT_TRUE(fake::files.at(journalPath)->bytes.empty());
}

TEST(ClippingStore, Utf8TitleAndFailedDeletionPreserveRecord) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(add(store, "one", (std::string(46, 'x') + "가").c_str()), Result::Added);
  EXPECT_EQ(std::string(store.clippingAt(0)->chapterTitle), std::string(46, 'x'));
  fake::failWrite = 0;
  EXPECT_FALSE(store.removeClippingAt(0));
  ASSERT_EQ(store.clippingCount(), 1u);
  std::string text;
  EXPECT_TRUE(store.readClippingText(0, text));
  EXPECT_EQ(text, "one");
}

TEST(ClippingStore, MovesFolderWithClipsAndDeletionJournalAndRollsBackFailure) {
  for (const int failure : {-1, 0, 1, 2, 3}) {
    fake::reset();
    fake::add("/books/sub/book.epub");
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/books/sub/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store), Result::Added);
    ASSERT_EQ(add(store, "two"), Result::Added);
    ASSERT_TRUE(store.prepareSync());
    ASSERT_TRUE(store.removeClippingAt(0));
    store.unload();
    const auto oldStore = storePath();
    const auto original = fake::files.at(oldStore)->bytes;
    const auto deleted = fake::files.at(oldStore + ".deleted")->bytes;
    fake::failRename = failure;
    const bool moved = ClippingStore::moveBook("/books", "/renamed");
    if (moved) {
      EXPECT_FALSE(Storage.exists("/books/sub/book.epub"));
      EXPECT_TRUE(Storage.exists("/renamed/sub/book.epub"));
      EXPECT_FALSE(Storage.exists(oldStore.c_str()));
      ASSERT_TRUE(store.loadForBook("/renamed/sub/book.epub", "", "", "epub"));
      EXPECT_EQ(store.clippingCount(), 1u);
      std::string text;
      EXPECT_TRUE(store.readClippingText(0, text));
      EXPECT_EQ(text, "two");
      uint32_t offset = 0;
      char id[65];
      EXPECT_TRUE(store.nextDeletion(offset, id));
      EXPECT_NE(id[0], 0);
    } else {
      EXPECT_TRUE(Storage.exists("/books/sub/book.epub"));
      EXPECT_FALSE(Storage.exists("/renamed/sub/book.epub"));
      EXPECT_EQ(fake::files.at(oldStore)->bytes, original);
      EXPECT_EQ(fake::files.at(oldStore + ".deleted")->bytes, deleted);
    }
  }
}

TEST(ClippingStore, MoveRefusesExistingDestinationHistoryAndDeleteCleansSidecars) {
  fake::reset();
  fake::add("/one.epub");
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/one.epub", "One", "", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  store.unload();
  ASSERT_TRUE(store.loadForBook("/two.epub", "Two", "", "epub"));
  ASSERT_EQ(add(store, "two"), Result::Added);
  store.unload();
  EXPECT_FALSE(ClippingStore::moveBook("/one.epub", "/two.epub"));
  EXPECT_TRUE(Storage.exists("/one.epub"));
  EXPECT_TRUE(ClippingStore::deleteForFilePath("/two.epub", "epub"));
  EXPECT_TRUE(ClippingStore::moveBook("/one.epub", "/two.epub"));
  const auto path = storePath();
  fake::add(path + ".deleted", std::string(65, 'x'));
  fake::add(path + ".bak");
  fake::add(path + ".tmp");
  EXPECT_TRUE(ClippingStore::deleteForFilePath("/two.epub", "epub"));
  EXPECT_FALSE(Storage.exists(path.c_str()));
  EXPECT_FALSE(Storage.exists((path + ".deleted").c_str()));
  EXPECT_FALSE(Storage.exists((path + ".bak").c_str()));
  EXPECT_FALSE(Storage.exists((path + ".tmp").c_str()));
}


TEST(ClippingStore, OversizedLegacyTextSurvivesRewritesAndRestart) {
  for (const size_t length : {CLIPPING_TEXT_MAX + 3, size_t{70001}}) {
    fake::reset();
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store), Result::Added);
    const auto path = storePath();
    store.unload();
    writeLegacyStore(path, length);
    const auto original = fake::files.at(path)->bytes;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_TRUE(store.hasOversizedText());
    std::string text;
    EXPECT_FALSE(store.readClippingText(0, text));
    ASSERT_TRUE(store.readClippingText(1, text));
    EXPECT_EQ(text, "normal");
    EXPECT_FALSE(store.prepareSync());
    EXPECT_FALSE(store.finishUploads());
    Clipping remote;
    snprintf(remote.id, sizeof(remote.id), "remote");
    EXPECT_FALSE(store.applyRemote(remote, "remote", false));
    fake::failRead = 1;  // Fail while streaming the original long record.
    EXPECT_EQ(add(store, "new"), Result::SaveFailed);
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    fake::failSyncPath = clippingTransaction::peerPath(path, 6);
    EXPECT_EQ(add(store, "new"), Result::SaveFailed);
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    fake::failClosePath = clippingTransaction::peerPath(path, 6);
    EXPECT_EQ(add(store, "new"), Result::SaveFailed);
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    fake::failClosePath = path;
    EXPECT_EQ(add(store, "new"), Result::SaveFailed);
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    fake::failRename = 1;  // Backup succeeds, promotion fails and is rolled back.
    EXPECT_EQ(add(store, "new"), Result::SaveFailed);
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    fake::failWrite = 30;  // Fail after several chunks have been written.
    EXPECT_EQ(add(store, "new"), Result::SaveFailed);
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    ASSERT_EQ(add(store, "new"), Result::Added);
    store.unload();
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(store.clippingCount(), 3u);
    EXPECT_EQ(store.clippingAt(0)->textLength, length);
    const auto& rewritten = fake::files.at(path)->bytes;
    ASSERT_EQ(rewritten.at(0), clippingTransaction::VERSION);
    const auto start = store.clippingAt(0)->textOffset;
    ASSERT_LE(start + length, rewritten.size());
    const auto expected = legacyText(length);
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), rewritten.begin() + start));
    ASSERT_TRUE(store.removeClippingAt(1));
    store.unload();
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(store.clippingCount(), 2u);
    ASSERT_EQ(store.clippingAt(0)->textLength, length);
    const auto& afterDelete = fake::files.at(path)->bytes;
    const auto offset = store.clippingAt(0)->textOffset;
    ASSERT_LE(offset + length, afterDelete.size());
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), afterDelete.begin() + offset));
    ASSERT_TRUE(store.removeClippingAt(0));
    EXPECT_FALSE(store.hasOversizedText());
    EXPECT_TRUE(store.prepareSync());
  }
}

TEST(ClippingStore, LegacyTextAtLimitCanStillBeSavedAndReopened) {
  for (const uint8_t version : {uint8_t{1}, uint8_t{4}}) {
    fake::reset();
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store), Result::Added);
    const auto path = storePath();
    store.unload();
    writeLegacyStore(path, CLIPPING_TEXT_MAX, version);
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    EXPECT_FALSE(store.hasOversizedText());
    ASSERT_EQ(add(store, "new"), Result::Added);
    store.unload();
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    std::string text;
    ASSERT_TRUE(store.readClippingText(0, text));
    EXPECT_EQ(text, legacyText(CLIPPING_TEXT_MAX));
    ASSERT_TRUE(store.readClippingText(1, text));
    EXPECT_EQ(text, "normal");
    ASSERT_TRUE(store.readClippingText(2, text));
    EXPECT_EQ(text, "new");
  }
}


TEST(ClippingStore, OwnerlessLegacyBackupIsNotClaimed) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  const auto path = storePath();
  store.unload();
  writeLegacyStore(path, 70001);
  const auto original = fake::files.at(path)->bytes;
  ASSERT_TRUE(Storage.rename(path.c_str(), (path + ".bak").c_str()));
  fake::add(path + ".tmp", "interrupted upgrade");
  EXPECT_FALSE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  EXPECT_FALSE(Storage.exists(path.c_str()));
  EXPECT_EQ(fake::files.at(path + ".bak")->bytes, original);
  ASSERT_TRUE(Storage.rename((path + ".bak").c_str(), path.c_str()));
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_TRUE(store.hasOversizedText());
  EXPECT_EQ(fake::files.at(path)->bytes, original);
  ASSERT_EQ(add(store, "new"), Result::Added);
  EXPECT_EQ(std::string(fake::files.at(path + ".tmp")->bytes.begin(),
                        fake::files.at(path + ".tmp")->bytes.end()), "interrupted upgrade");
  store.unload();
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(store.clippingAt(0)->textLength, 70001u);
  const auto& rewritten = fake::files.at(path)->bytes;
  const auto offset = store.clippingAt(0)->textOffset;
  ASSERT_LE(offset + 70001, rewritten.size());
  const auto expected = legacyText(70001);
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(), rewritten.begin() + offset));
}


TEST(ClippingStore, ExistingScratchAndBackupAreNeverOverwrittenOrRemoved) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  ASSERT_TRUE(store.prepareSync());
  const auto path = storePath();
  const auto original = fake::files.at(path)->bytes;
  // Scratch and backup may alias the source's data; neither may be truncated
  // or removed merely because its name matches our transaction convention.
  fake::files[path + ".tmp"] = fake::files.at(path);
  EXPECT_EQ(add(store, "new"), Result::SaveFailed);
  EXPECT_EQ(fake::files.at(path)->bytes, original);
  EXPECT_EQ(fake::files.at(path + ".tmp")->bytes, original);
  EXPECT_FALSE(store.removeClippingAt(0));
  EXPECT_FALSE(Storage.exists((path + ".deleted").c_str()));
  ASSERT_TRUE(Storage.remove((path + ".tmp").c_str()));
  fake::files[path + ".bak"] = fake::files.at(path);
  EXPECT_EQ(add(store, "new"), Result::SaveFailed);
  EXPECT_EQ(fake::files.at(path)->bytes, original);
  EXPECT_EQ(fake::files.at(path + ".bak")->bytes, original);
  ASSERT_TRUE(Storage.remove((path + ".bak").c_str()));
  EXPECT_EQ(add(store, "new"), Result::Added);
}


TEST(ClippingStore, OwnedTransactionRecoversAtPublicationBoundaries) {
  for (int cut = 0; cut != 6; ++cut) {
    fake::reset();
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store, "original"), Result::Added);
    const auto path = storePath();
    const auto original = fake::files.at(path)->bytes;
    store.unload();
    clippingTransaction::Token token{};
    ASSERT_TRUE(clippingTransaction::begin(path, "/book.epub", token));
    if (cut > 0) {
      auto stage = Storage.open((clippingTransaction::peerPath(path, 6)).c_str(), O_WRONLY | O_CREAT | O_EXCL);
      ASSERT_TRUE(stage);
      auto bytes = original;
      ASSERT_EQ(bytes[0], clippingTransaction::VERSION);
      std::copy(token.begin(), token.end(), bytes.begin() + 1);
      const size_t size = cut == 1 ? 17 : bytes.size();
      ASSERT_EQ(stage.write(bytes.data(), size), size);
      ASSERT_TRUE(stage.sync());
      ASSERT_TRUE(stage.close());
      if (cut == 2) fake::failRename = 0;       // ready persisted, before old rename
      if (cut == 3) fake::failRename = 1;       // old renamed, before promotion
      if (cut == 4) fake::failRemovePath = clippingTransaction::peerPath(path, 7); // promoted, cleanup pending
      if (cut == 5) fake::failRemovePath = clippingTransaction::peerPath(path, 5); // prior removed, receipt remains
      if (cut >= 2) ASSERT_FALSE(clippingTransaction::publish(path, "/book.epub", token));
    }
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub")) << cut;
    ASSERT_EQ(store.clippingCount(), 1u);
    std::string text;
    ASSERT_TRUE(store.readClippingText(0, text));
    EXPECT_EQ(text, "original");
    for (size_t i = 5; i < 8; ++i) EXPECT_FALSE(Storage.exists(clippingTransaction::peerPath(path, i).c_str()));
    EXPECT_EQ(add(store, "next"), Result::Added);
  }
}

TEST(ClippingStore, UnknownTransactionArtifactsArePreservedAndBlockDestructiveOperations) {
  for (size_t index = 5; index < 8; ++index) {
    fake::reset();
    fake::add("/book.epub", "book");
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store), Result::Added);
    const auto path = storePath();
    store.unload();
    const auto original = fake::files.at(path)->bytes;
    const auto sidecar = clippingTransaction::peerPath(path, index);
    fake::add(sidecar, "unrecognized transaction");
    EXPECT_FALSE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    EXPECT_FALSE(ClippingStore::moveBook("/book.epub", "/new.epub"));
    EXPECT_FALSE(ClippingStore::deleteForFilePath("/book.epub", "epub"));
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    EXPECT_EQ(std::string(fake::files.at(sidecar)->bytes.begin(), fake::files.at(sidecar)->bytes.end()),
              "unrecognized transaction");
  }
}

TEST(ClippingStore, TornReceiptAndTornStageRemainUntouched) {
  for (bool tearReceipt : {false, true}) {
    fake::reset();
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store), Result::Added);
    const auto path = storePath();
    const auto original = fake::files.at(path)->bytes;
    store.unload();
    clippingTransaction::Token token{};
    ASSERT_TRUE(clippingTransaction::begin(path, "/book.epub", token));
    if (tearReceipt) fake::files.at(clippingTransaction::peerPath(path, 5))->bytes.pop_back();
    else fake::add(clippingTransaction::peerPath(path, 6), "torn");
    const auto receipt = fake::files.at(clippingTransaction::peerPath(path, 5))->bytes;
    EXPECT_FALSE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    EXPECT_EQ(fake::files.at(clippingTransaction::peerPath(path, 5))->bytes, receipt);
    if (!tearReceipt) EXPECT_TRUE(Storage.exists((clippingTransaction::peerPath(path, 6)).c_str()));
  }
}

TEST(ClippingStore, AliasedReceiptOrStageIsNeverStampedOrRetired) {
  for (bool aliasReceipt : {false, true}) {
    fake::reset();
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store), Result::Added);
    const auto path = storePath();
    const auto original = fake::files.at(path)->bytes;
    store.unload();
    clippingTransaction::Token token{};
    ASSERT_TRUE(clippingTransaction::begin(path, "/book.epub", token));
    auto stage = Storage.open((clippingTransaction::peerPath(path, 6)).c_str(), O_WRONLY | O_CREAT | O_EXCL);
    auto bytes = original;
    std::copy(token.begin(), token.end(), bytes.begin() + 1);
    ASSERT_EQ(stage.write(bytes.data(), bytes.size()), bytes.size());
    ASSERT_TRUE(stage.sync());
    ASSERT_TRUE(stage.close());
    const auto receipt = fake::files.at(clippingTransaction::peerPath(path, 5))->bytes;
    const auto protectedPath = clippingTransaction::peerPath(path, aliasReceipt ? 5 : 6);
    fake::files[path + ".tmp"] = fake::files.at(protectedPath);
    EXPECT_FALSE(clippingTransaction::publish(path, "/book.epub", token));
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    EXPECT_EQ(fake::files.at(clippingTransaction::peerPath(path, 5))->bytes, receipt);
    EXPECT_TRUE(Storage.exists((path + ".tmp").c_str()));
  }
}

TEST(ClippingStore, TornReadyStampAndWrongBookIdentityAreUnavailable) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  const auto path = storePath();
  const auto original = fake::files.at(path)->bytes;
  store.unload();
  clippingTransaction::Token token{};
  ASSERT_TRUE(clippingTransaction::begin(path, "/book.epub", token));
  EXPECT_FALSE(clippingTransaction::recover(path, "/different.epub"));
  const auto receiptPath = clippingTransaction::peerPath(path, 5);
  auto& receipt = fake::files.at(receiptPath)->bytes;
  receipt.insert(receipt.end(), {'R', 'D'});  // Power cut during ready stamp.
  const auto torn = receipt;
  EXPECT_FALSE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  EXPECT_EQ(fake::files.at(path)->bytes, original);
  EXPECT_EQ(fake::files.at(receiptPath)->bytes, torn);
}


TEST(ClippingStore, OwnedTransactionDirectoryIsRemovedButExistingEmptyDirectorySurvives) {
  fake::reset();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
  ASSERT_EQ(add(store), Result::Added);
  const auto path = storePath();
  const auto directory = clippingTransaction::transactionDir(path);
  EXPECT_FALSE(Storage.exists(directory.c_str()));
  ASSERT_TRUE(Storage.mkdir(directory.c_str(), false));
  ASSERT_EQ(add(store, "second"), Result::Added);
  EXPECT_TRUE(Storage.exists(directory.c_str()));
  EXPECT_TRUE(fake::files.at(directory)->directory);
}

TEST(ClippingStore, UnannotatedOpenDoesNotScanSavedClippingsAfterTransactionRootExists) {
  fake::reset();
  fake::add("/.crosspoint/clippings/.transactions", "");
  fake::files.at("/.crosspoint/clippings/.transactions")->directory = true;
  fake::add("/.crosspoint/clippings/another-book.bin", "other saved data");
  fake::checkedNameScans.clear();
  fake::checkedVisits.clear();
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/unannotated.epub", "", "", "epub"));
  EXPECT_EQ(fake::checkedNameScans["/.crosspoint/clippings"], 0u);
  EXPECT_EQ(fake::checkedVisits["/.crosspoint/clippings"], 0u);
#if defined(SIMULATOR)
  EXPECT_EQ(fake::checkedVisits["/.crosspoint/clippings/.transactions"], 1u);
#else
  EXPECT_EQ(fake::checkedNameScans["/.crosspoint/clippings/.transactions"], 1u);
#endif
  EXPECT_EQ(store.clippingCount(), 0u);
}

TEST(ClippingStore, AbsentClippingsDirectoryIsCheckedWithoutCreatingIt) {
  fake::reset();
  fake::add("/.crosspoint", "");
  fake::files.at("/.crosspoint")->directory = true;
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/unannotated.epub", "", "", "epub"));
  EXPECT_EQ(fake::checkedAbsences["/.crosspoint/clippings"], 1u);
  EXPECT_FALSE(Storage.exists("/.crosspoint/clippings"));
}

TEST(ClippingStore, FirstOpenWithLegacyClippingsChecksMissingTransactionRootOnce) {
  fake::reset();
  for (int i = 0; i < 200; ++i)
    fake::add("/.crosspoint/clippings/other-" + std::to_string(i) + ".bin", "saved");
  ClippingStore store;
  ASSERT_TRUE(store.loadForBook("/unannotated.epub", "", "", "epub"));
  EXPECT_EQ(fake::checkedAbsences["/.crosspoint/clippings/.transactions"], 1u);
  EXPECT_FALSE(Storage.exists("/.crosspoint/clippings/.transactions"));
  EXPECT_EQ(store.clippingCount(), 0u);
}


TEST(ClippingStore, SyncFailureAtEveryPublicationBoundaryPreservesOriginal) {
  for (int fail = 0; fail < 4; ++fail) {
    fake::reset();
    ClippingStore store;
    ASSERT_TRUE(store.loadForBook("/book.epub", "Book", "Author", "epub"));
    ASSERT_EQ(add(store, "original"), Result::Added);
    const auto path = storePath();
    const auto original = fake::files.at(path)->bytes;
    fake::failSync = fail;
    EXPECT_EQ(add(store, "new"), Result::SaveFailed) << fail;
    EXPECT_TRUE(fake::failureTriggered) << fail;
    EXPECT_EQ(fake::files.at(path)->bytes, original);
    // Simulate a restart without invoking unload(), which normally retries a
    // failed dirty save and would legitimately issue a fresh token.
    ClippingStore reopened;
    ASSERT_TRUE(reopened.loadForBook("/book.epub", "Book", "Author", "epub")) << fail;
    ASSERT_EQ(reopened.clippingCount(), 1u);
    std::string text;
    ASSERT_TRUE(reopened.readClippingText(0, text));
    EXPECT_EQ(text, "original");
    EXPECT_EQ(fake::files.at(path)->bytes, original);
  }
}
