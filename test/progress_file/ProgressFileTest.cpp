#include <gtest/gtest.h>

#include "ProgressFile.h"

namespace {
class ProgressFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    progressTest::bytes.clear();
    progressTest::exists = false;
    progressTest::tempExists = false;
    progressTest::failOpen = false;
    progressTest::canProveAbsent = true;
    progressTest::canProveTempAbsent = true;
    progressTest::tempBytes.clear();
    progressTest::readLimit = -1;
    progressTest::writeLimit = -1;
    progressTest::failClose = false;
    progressTest::failRename = false;
    progressTest::failRemove = false;
  }
};

TEST_F(ProgressFileTest, MissingMustBeProvenAndOpenFailureIsNotMissing) {
  uint8_t data[10] = {};
  size_t size = 99;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::Missing);
  EXPECT_EQ(size, 0u);
  progressTest::tempExists = true;
  progressTest::tempBytes = {1, 0, 9, 0, 15, 0};
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
  EXPECT_EQ(progressTest::tempBytes, (std::vector<uint8_t>{1, 0, 9, 0, 15, 0}));
  progressTest::exists = true;
  progressTest::bytes = {0, 0, 3, 0};
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
  EXPECT_EQ(progressTest::bytes, (std::vector<uint8_t>{0, 0, 3, 0}));
  progressTest::exists = false;
  progressTest::tempExists = false;
  progressTest::canProveTempAbsent = false;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
  progressTest::canProveTempAbsent = true;
  progressTest::canProveAbsent = false;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
  progressTest::exists = true;
  progressTest::failOpen = true;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
}

TEST_F(ProgressFileTest, FailedRenameDoesNotLoseTempOnNextSave) {
  const uint8_t oldPosition[] = {1, 0, 3, 0};
  const uint8_t firstPosition[] = {1, 0, 5, 0, 20, 0};
  const uint8_t nextPosition[] = {1, 0, 6, 0, 20, 0};
  ASSERT_TRUE(ProgressFile::writeAtomic("/book", oldPosition, sizeof(oldPosition)));
  EXPECT_EQ(progressTest::bytes, (std::vector<uint8_t>{1, 0, 3, 0}));
  progressTest::failRename = true;
  EXPECT_FALSE(ProgressFile::writeAtomic("/book", firstPosition, sizeof(firstPosition)));
  ASSERT_FALSE(progressTest::exists);
  ASSERT_TRUE(progressTest::tempExists);
  EXPECT_FALSE(ProgressFile::writeAtomic("/book", nextPosition, sizeof(nextPosition)));
  EXPECT_EQ(progressTest::tempBytes, (std::vector<uint8_t>{1, 0, 5, 0, 20, 0}));
}

TEST_F(ProgressFileTest, ShortWriteAndCloseFailureKeepCanonicalProgress) {
  const uint8_t nextPosition[] = {1, 0, 5, 0, 20, 0};
  const std::vector<uint8_t> original = {1, 0, 3, 0};
  progressTest::exists = true;
  progressTest::bytes = original;
  progressTest::writeLimit = 3;
  EXPECT_FALSE(ProgressFile::writeAtomic("/book", nextPosition, sizeof(nextPosition)));
  EXPECT_EQ(progressTest::bytes, original);
  EXPECT_TRUE(progressTest::tempExists);
  progressTest::tempExists = false;
  progressTest::writeLimit = -1;
  progressTest::failClose = true;
  EXPECT_FALSE(ProgressFile::writeAtomic("/book", nextPosition, sizeof(nextPosition)));
  EXPECT_EQ(progressTest::bytes, original);
  EXPECT_TRUE(progressTest::tempExists);
}

TEST_F(ProgressFileTest, FailedRemovalPreservesBothVersions) {
  const uint8_t nextPosition[] = {1, 0, 5, 0, 20, 0};
  const std::vector<uint8_t> original = {1, 0, 3, 0};
  progressTest::exists = true;
  progressTest::bytes = original;
  progressTest::failRemove = true;
  EXPECT_FALSE(ProgressFile::writeAtomic("/book", nextPosition, sizeof(nextPosition)));
  EXPECT_EQ(progressTest::bytes, original);
  EXPECT_EQ(progressTest::tempBytes, (std::vector<uint8_t>{1, 0, 5, 0, 20, 0}));
}

TEST_F(ProgressFileTest, ShortReadNeverBecomesLegacyProgressAndRetryRestoresBytes) {
  progressTest::exists = true;
  progressTest::bytes = {1, 0, 7, 0, 15, 0, 9, 8, 7, 6};
  const auto original = progressTest::bytes;
  uint8_t data[10] = {};
  size_t size = 0;
  for (const int shortCount : {4, 6, -2}) {
    progressTest::readLimit = shortCount;
    EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
    EXPECT_EQ(progressTest::bytes, original);
  }
  progressTest::readLimit = -1;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::Loaded);
  EXPECT_EQ(size, original.size());
  EXPECT_TRUE(std::equal(original.begin(), original.end(), data));
}

TEST_F(ProgressFileTest, ReadsAllSupportedLengthsAndPreservesMalformedFallback) {
  progressTest::exists = true;
  uint8_t data[10] = {};
  size_t size = 0;
  for (const size_t length : {4u, 6u, 10u}) {
    progressTest::bytes.assign(length, 42);
    EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::Loaded);
    EXPECT_EQ(size, length);
  }
  progressTest::bytes.assign(3, 42);
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::Invalid);
  progressTest::readLimit = 2;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
  progressTest::readLimit = -1;
  progressTest::failClose = true;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
  progressTest::failClose = false;
  progressTest::bytes.clear();
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
}

TEST_F(ProgressFileTest, FourByteXtcProgressRequiresCompleteRead) {
  progressTest::exists = true;
  progressTest::bytes = {0x78, 0x56, 0x34, 0x12};
  uint8_t data[10] = {};
  size_t size = 0;
  progressTest::readLimit = 3;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::IoError);
  progressTest::readLimit = -1;
  EXPECT_EQ(ProgressFile::read("/book", data, size), ProgressFile::ReadResult::Loaded);
  ASSERT_EQ(size, 4u);
  EXPECT_EQ(std::vector<uint8_t>(data, data + size), progressTest::bytes);
}
}  // namespace
