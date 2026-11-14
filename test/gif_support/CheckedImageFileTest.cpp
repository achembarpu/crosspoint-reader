#include <CheckedImageFile.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace {
class CheckedImageFileTest : public ::testing::Test {
 protected:
  std::string path;
  void SetUp() override {
    path = (std::filesystem::temp_directory_path() /
            (std::string("crosspoint-image-file-") + ::testing::UnitTest::GetInstance()->current_test_info()->name()))
               .string();
    HalFileTest::maxNextWrite = SIZE_MAX;
    HalFileTest::failNextClose = false;
    HalFileTest::failNextRename = false;
    HalFileTest::failNextReplaceAfterRemove = false;
  }
  void TearDown() override {
    HalFileTest::maxNextWrite = SIZE_MAX;
    HalFileTest::failNextClose = false;
    HalFileTest::failNextRename = false;
    HalFileTest::failNextReplaceAfterRemove = false;
    Storage.remove(path);
    Storage.remove(path + ".tmp");
  }
};

TEST_F(CheckedImageFileTest, RejectsIgnoredShortWrite) {
  {
    CheckedImageFile output("IMG", path);
    ASSERT_TRUE(output.open());
    const uint8_t bytes[] = {1, 2, 3, 4};
    HalFileTest::maxNextWrite = 2;
    EXPECT_EQ(output.write(bytes, sizeof(bytes)), 2u);
    EXPECT_EQ(output.write(bytes, sizeof(bytes)), sizeof(bytes));
    EXPECT_FALSE(output.publish());
  }
  EXPECT_FALSE(Storage.exists(path.c_str()));
  EXPECT_FALSE(Storage.exists((path + ".tmp").c_str()));
}

TEST_F(CheckedImageFileTest, CleansUpWhenPublishFails) {
  {
    CheckedImageFile output("IMG", path);
    ASSERT_TRUE(output.open());
    ASSERT_EQ(output.write(uint8_t{42}), 1u);
    HalFileTest::failNextRename = true;
    EXPECT_FALSE(output.publish());
  }
  EXPECT_FALSE(Storage.exists(path.c_str()));
  EXPECT_FALSE(Storage.exists((path + ".tmp").c_str()));
}

TEST_F(CheckedImageFileTest, KeepsExistingUserTemporaryFile) {
  std::ofstream(path + ".tmp") << "recover";
  {
    CheckedImageFile output("IMG", path);
    EXPECT_FALSE(output.openPreservingTemporary());
  }
  EXPECT_EQ(std::filesystem::file_size(path + ".tmp"), 7u);
}

TEST_F(CheckedImageFileTest, RetainsCompleteUserImageWhenReplacementFails) {
  std::ofstream(path) << "old";
  {
    CheckedImageFile output("IMG", path);
    ASSERT_TRUE(output.open());
    ASSERT_EQ(output.write(uint8_t{42}), 1u);
    HalFileTest::failNextReplaceAfterRemove = true;
    EXPECT_FALSE(output.publishReplacingKeepingTemporary());
  }
  ASSERT_TRUE(Storage.exists((path + ".tmp").c_str()));
  EXPECT_EQ(std::filesystem::file_size(path + ".tmp"), 1u);
}

TEST_F(CheckedImageFileTest, RejectsCloseFailureAndKeepsOldFile) {
  std::ofstream(path) << "old";
  {
    CheckedImageFile output("IMG", path);
    ASSERT_TRUE(output.open());
    ASSERT_EQ(output.write(uint8_t{42}), 1u);
    HalFileTest::failNextClose = true;
    EXPECT_FALSE(output.publishReplacing());
  }
  EXPECT_EQ(std::filesystem::file_size(path), 3u);
  EXPECT_FALSE(Storage.exists((path + ".tmp").c_str()));
}
}  // namespace
