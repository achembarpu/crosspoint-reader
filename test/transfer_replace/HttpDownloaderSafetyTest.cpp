#include <HalStorage.h>
#include <ResumableFetch.h>
#include <gtest/gtest.h>
#include <nvs.h>

#include "HttpDownloader.h"
#include "TransferAdmission.h"

bool invalidateBookDerivedCache(const std::string&) { return true; }
bool isPathDefinitelyAbsent(const std::string& path) { return !fake::files.count(path); }
int bookGuardChecks = 0;
bool bookStateDefinitelyAbsent(const std::string& path) {
  ++bookGuardChecks;
  return !fake::files.count(path) && !fake::files.count("/.crosspoint/epub_42/progress.bin");
}
bool bookStateDefinitelyAbsentExceptBook(const std::string& path) {
  return fake::files.count(path) && !fake::files.count("/.crosspoint/epub_42/progress.bin");
}

namespace {
constexpr const char* BOOK = "/books/book.epub";
constexpr const char* PROGRESS = "/.crosspoint/epub_42/progress.bin";

class HttpDownloaderSafetyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake_nvs::reset();
    transferadmission::clearAfterRecovery();
    fake_http::status = 200;
    fake_http::authChallenge.clear();
    fake_http::restart = false;
    bookGuardChecks = 0;
    fake::add(BOOK, "original book");
    fake::add(PROGRESS, "saved progress");
  }
  void originalIntact() {
    EXPECT_EQ(fake::files.at(BOOK)->bytes, "original book");
    EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "saved progress");
    EXPECT_FALSE(transferadmission::isBusy());
  }
};

TEST_F(HttpDownloaderSafetyTest, ReportsFinalAuthenticationChallengeAndClearsItOnSuccess) {
  HttpDownloader::FetchOptions options;
  std::string challenge = "stale";
  options.wwwAuthenticateOut = &challenge;
  fake_http::status = 401;
  fake_http::authChallenge = "Bearer realm=books, Basic realm=books";
  const auto accept = [](const uint8_t*, size_t) { return true; };
  EXPECT_FALSE(HttpDownloader::fetchUrl("https://example.test/feed", accept, options));
  EXPECT_EQ(challenge, fake_http::authChallenge);
  fake_http::status = 200;
  EXPECT_TRUE(HttpDownloader::fetchUrl("https://example.test/feed", accept, options));
  EXPECT_TRUE(challenge.empty());
}

TEST_F(HttpDownloaderSafetyTest, RejectsHtmlBeforePublishingBothGetAndPost) {
  fake_http::body = "<html>Server error</html>";
  EXPECT_EQ(
      HttpDownloader::downloadToFile("https://example.test/book", BOOK, nullptr, nullptr, "", "", {}, false, true),
      HttpDownloader::INVALID_CONTENT);
  originalIntact();
  EXPECT_EQ(
      HttpDownloader::postToFile("https://example.test/book", "license", "text/plain", BOOK, nullptr, nullptr, true),
      HttpDownloader::INVALID_CONTENT);
  originalIntact();
}

TEST_F(HttpDownloaderSafetyTest, RangeRestartRechecksSignatureAndPreservesProgress) {
  fake_http::body = std::string("PK\x03\x04", 4) + "valid epub";
  fake_http::restart = true;
  EXPECT_EQ(
      HttpDownloader::downloadToFile("https://example.test/book", BOOK, nullptr, nullptr, "", "", {}, false, true),
      HttpDownloader::OK);
  EXPECT_EQ(fake::files.at(BOOK)->bytes, fake_http::body);
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "saved progress");
  EXPECT_FALSE(transferadmission::isBusy());
}

TEST_F(HttpDownloaderSafetyTest, RejectsInvalidZipBeforePublishingBothGetAndPost) {
  fake_http::body = std::string("PK\x03\x04", 4) + "not an epub";
  EXPECT_EQ(
      HttpDownloader::downloadToFile("https://example.test/book", BOOK, nullptr, nullptr, "", "", {}, false, true),
      HttpDownloader::INVALID_CONTENT);
  originalIntact();
  EXPECT_EQ(
      HttpDownloader::postToFile("https://example.test/book", "license", "text/plain", BOOK, nullptr, nullptr, true),
      HttpDownloader::INVALID_CONTENT);
  originalIntact();
}

TEST_F(HttpDownloaderSafetyTest, PostCanRequireAnAbsentDestination) {
  fake_http::body = std::string("PK\x03\x04", 4) + "valid epub";
  EXPECT_EQ(HttpDownloader::postToFile("https://example.test/book", "license", "text/plain", BOOK, nullptr, nullptr,
                                       true, true),
            HttpDownloader::DESTINATION_EXISTS);
  originalIntact();
  EXPECT_EQ(HttpDownloader::postToFile("https://example.test/book", "license", "text/plain", "/books/new.epub", nullptr,
                                       nullptr, true, true),
            HttpDownloader::OK);
  EXPECT_EQ(fake::files.at("/books/new.epub")->bytes, fake_http::body);
  originalIntact();
}

TEST_F(HttpDownloaderSafetyTest, PostRechecksReadingStateBeforePublication) {
  const char* destination = "/books/new.epub";
  fake::files.erase(PROGRESS);
  fake_http::body = std::string("PK\x03\x04", 4) + "valid epub";
  const auto createStateDuringDownload = [](size_t, size_t) { fake::add(PROGRESS, "late progress"); };
  EXPECT_EQ(HttpDownloader::postToFile("https://example.test/book", "license", "text/plain", destination,
                                       createStateDuringDownload, nullptr, true, true, bookStateDefinitelyAbsent),
            HttpDownloader::FILE_ERROR);
  EXPECT_EQ(bookGuardChecks, 2);  // Admission succeeded, then publication rechecked.
  EXPECT_FALSE(fake::files.count(destination));
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "late progress");
  EXPECT_FALSE(transferadmission::isBusy());
}

TEST_F(HttpDownloaderSafetyTest, GetCanRequireAnAbsentDestination) {
  fake_http::body = std::string("PK\x03\x04", 4) + "valid epub";
  EXPECT_EQ(HttpDownloader::downloadToFile("https://example.test/book", BOOK, nullptr, nullptr, "", "", {}, false, true,
                                           nullptr, nullptr, true),
            HttpDownloader::DESTINATION_EXISTS);
  originalIntact();
  EXPECT_EQ(HttpDownloader::downloadToFile("https://example.test/book", "/books/new.epub", nullptr, nullptr, "", "", {},
                                           false, true, nullptr, nullptr, true),
            HttpDownloader::OK);
  EXPECT_EQ(fake::files.at("/books/new.epub")->bytes, fake_http::body);
  originalIntact();
}

TEST_F(HttpDownloaderSafetyTest, RejectedStagedFontDoesNotReplaceExistingFile) {
  fake_http::body = "bad font";
  const auto validator = [](const char* path, void*) { return fake::files.at(path)->bytes == "valid font"; };
  EXPECT_EQ(HttpDownloader::downloadToFile("https://example.test/font", BOOK, nullptr, nullptr, "", "", {}, false,
                                           false, validator, nullptr),
            HttpDownloader::INVALID_CONTENT);
  originalIntact();
  fake_http::body = "valid font";
  EXPECT_EQ(HttpDownloader::downloadToFile("https://example.test/font", BOOK, nullptr, nullptr, "", "", {}, false,
                                           false, validator, nullptr),
            HttpDownloader::OK);
  EXPECT_EQ(fake::files.at(BOOK)->bytes, "valid font");
  EXPECT_EQ(fake::files.at(PROGRESS)->bytes, "saved progress");
}
}  // namespace
