#include <HalStorage.h>
#include <ResumableFetch.h>
#include <gtest/gtest.h>
#include <nvs.h>

#include "HttpDownloader.h"
#include "TransferAdmission.h"
#include "activities/browser/OpdsCoverStage.h"

bool invalidateBookDerivedCache(const std::string&) { return true; }
bool isPathDefinitelyAbsent(const std::string& path) { return !fake::files.count(path); }
bool bookStateDefinitelyAbsent(const std::string& path) { return !fake::files.count(path); }
bool bookStateDefinitelyAbsentExceptBook(const std::string& path) { return fake::files.count(path); }

namespace {
constexpr const char* OLD_JPG = "/.crosspoint/opds_cover.jpg";
constexpr const char* OLD_PNG = "/.crosspoint/opds_cover.png";

class OpdsCoverStageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake_nvs::reset();
    transferadmission::clearAfterRecovery();
    fake_http::status = 200;
    fake_http::restart = false;
    fake_http::body = "cover bytes";
    fake::add(OLD_JPG, "existing jpg");
    fake::add(OLD_PNG, "existing png");
    fake::add("/.crosspoint/.bundle-stage-0", "", true);
    fake::add("/.crosspoint/.bundle-stage-0/0.jpg", "interrupted cover");
  }

  void oldFilesIntact() {
    EXPECT_EQ(fake::files.at(OLD_JPG)->bytes, "existing jpg");
    EXPECT_EQ(fake::files.at(OLD_PNG)->bytes, "existing png");
    EXPECT_EQ(fake::files.at("/.crosspoint/.bundle-stage-0/0.jpg")->bytes, "interrupted cover");
  }
};

TEST_F(OpdsCoverStageTest, SuccessfulDownloadUsesOwnedFileUntilDetailsClose) {
  std::string path;
  {
    OpdsCoverStage cover(false);
    ASSERT_TRUE(cover.begin());
    path = cover.path();
    EXPECT_EQ(path, "/.crosspoint/.bundle-stage-1/0.jpg");
    ASSERT_EQ(HttpDownloader::downloadToFile("https://example.test/cover", path, nullptr, nullptr, "", "", {}, false,
                                             false, nullptr, nullptr, true),
              HttpDownloader::OK);
    cover.markPublished();
    EXPECT_EQ(fake::files.at(path)->bytes, "cover bytes");
    oldFilesIntact();
  }
  EXPECT_FALSE(fake::files.count(path));
  EXPECT_FALSE(fake::files.count("/.crosspoint/.bundle-stage-1"));
  oldFilesIntact();
}

TEST_F(OpdsCoverStageTest, FailedDownloadPreservesOldFilesAndDoesNotRemoveUnexpectedDestination) {
  std::string path;
  {
    OpdsCoverStage cover(true);
    ASSERT_TRUE(cover.begin());
    path = cover.path();
    fake_http::status = 503;
    EXPECT_EQ(HttpDownloader::downloadToFile("https://example.test/cover", path, nullptr, nullptr, "", "", {}, false,
                                             false, nullptr, nullptr, true),
              HttpDownloader::HTTP_ERROR);
    oldFilesIntact();
  }
  EXPECT_FALSE(fake::files.count(path));
  EXPECT_FALSE(fake::files.count("/.crosspoint/.bundle-stage-1"));

  {
    OpdsCoverStage cover(true);
    ASSERT_TRUE(cover.begin());
    path = cover.path();
    fake::add(path, "unexpected file");
    EXPECT_EQ(HttpDownloader::downloadToFile("https://example.test/cover", path, nullptr, nullptr, "", "", {}, false,
                                             false, nullptr, nullptr, true),
              HttpDownloader::DESTINATION_EXISTS);
  }
  EXPECT_EQ(fake::files.at(path)->bytes, "unexpected file");
  oldFilesIntact();
}

TEST_F(OpdsCoverStageTest, PendingRecoveryRetainsPartialCoverAndDirectory) {
  std::string path;
  {
    OpdsCoverStage cover(false);
    ASSERT_TRUE(cover.begin());
    path = cover.path();
    fake_http::body = std::string(9000, 'x');
    fake::failWritePath = path;
    fake::writesUntilFailure = 1;
    fake::failRemove.insert(path);
    EXPECT_EQ(HttpDownloader::downloadToFile("https://example.test/cover", path, nullptr, nullptr, "", "", {}, false,
                                             false, nullptr, nullptr, true),
              HttpDownloader::FILE_ERROR);
    EXPECT_TRUE(ProtectedFileReplacement::hasPending());
  }
  ASSERT_TRUE(fake::files.count(path));
  EXPECT_EQ(fake::files.at(path)->bytes, std::string(4096, 'x'));
  EXPECT_TRUE(fake::files.count("/.crosspoint/.bundle-stage-1"));
  oldFilesIntact();
}
}  // namespace
