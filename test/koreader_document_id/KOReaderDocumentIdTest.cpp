#include <gtest/gtest.h>
#include <HalStorage.h>
#include <MD5Builder.h>

#include "KOReaderDocumentId.h"

class KOReaderDocumentIdTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::bytes.resize(6000);
    for (size_t i = 0; i < fake::bytes.size(); ++i) fake::bytes[i] = static_cast<uint8_t>(i % 251);
    fake::openOk = true;
    fake::failedSeek = -1;
    fake::failReadAfter = -1;
    fake::maxRead = 1024;
    fake::readCount = 0;
  }
};

TEST_F(KOReaderDocumentIdTest, HashesEveryRequestedChunkEvenAfterShortReads) {
  fake::maxRead = 17;
  EXPECT_EQ(KOReaderDocumentId::calculate("book.epub"), "hash");
  std::vector<uint8_t> expected;
  for (const size_t offset : {0u, 1024u, 4096u})
    expected.insert(expected.end(), fake::bytes.begin() + offset, fake::bytes.begin() + offset + 1024);
  EXPECT_EQ(fake::hashed, expected);
}

TEST_F(KOReaderDocumentIdTest, FailsInsteadOfHashingPartialData) {
  fake::failedSeek = 1024;
  EXPECT_TRUE(KOReaderDocumentId::calculate("book.epub").empty());
  fake::failedSeek = -1;
  fake::failReadAfter = 1;
  EXPECT_TRUE(KOReaderDocumentId::calculate("book.epub").empty());
  fake::failReadAfter = -1;
  fake::maxRead = 0;
  EXPECT_TRUE(KOReaderDocumentId::calculate("book.epub").empty());
}
