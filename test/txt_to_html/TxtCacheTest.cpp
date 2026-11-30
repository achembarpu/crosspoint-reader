#include <HalStorage.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "Txt.h"

TEST(TxtCacheValidation, StorageFailuresDoNotInvalidateExistingReadingState) {
  const std::string dir = testing::TempDir() + "txt-cache-validation";
  const std::string source = dir + "/book.txt";
  const std::string cache = dir + "/cache";
  const std::string html = cache + "/html/0.html";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(cache + "/html");
  std::filesystem::create_directories(cache + "/sections");
  {
    std::ofstream(source) << "Book content";
  }
  {
    std::ofstream(html) << "<!-- TXT_CACHE_VERSION: 2 -->\n<body>text</body>";
  }
  {
    std::ofstream(cache + "/progress.bin") << "saved position";
  }
  {
    std::ofstream(cache + "/sections/0.bin") << "saved section";
  }
  const auto contents = [](const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const std::string originalHtml = contents(html);
  const std::string originalProgress = contents(cache + "/progress.bin");
  const std::string originalSection = contents(cache + "/sections/0.bin");
  constexpr size_t sourceSize = 12;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Valid);

  HalFileTest::failNextOpen = true;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  HalFileTest::failNextRead = true;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  HalFileTest::failNextClose = true;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  HalFileTest::opensBeforeFailure = 1;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  EXPECT_EQ(contents(html), originalHtml);
  EXPECT_EQ(contents(cache + "/progress.bin"), originalProgress);
  EXPECT_EQ(contents(cache + "/sections/0.bin"), originalSection);
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Valid);

  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize + 1), Txt::CacheStatus::Invalid);
  EXPECT_EQ(contents(cache + "/sections/0.bin"), originalSection);
  {
    std::ofstream(html, std::ios::trunc) << "<!-- TXT_CACHE_VERSION: 1 -->\n<body>text</body>";
  }
  HalFileTest::opensBeforeFailure = 1;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Invalid);
  EXPECT_EQ(contents(cache + "/sections/0.bin"), originalSection);
  {
    std::ofstream(source, std::ios::trunc);
  }
  EXPECT_EQ(Txt::validateCache(source, cache, 0), Txt::CacheStatus::Invalid);
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Invalid);
  {
    std::ofstream(source) << "Book content";
  }
  HalFileTest::sizesBeforeZero = 1;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  {
    std::ofstream(source, std::ios::trunc);
  }
  HalFileTest::failNextSeek = true;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  HalFileTest::readsBeforeError = 1;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  {
    std::ofstream(source) << "Book content";
  }
  std::filesystem::remove_all(cache + "/html");
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Valid);
  HalFileTest::failAbsenceChecks = true;
  EXPECT_EQ(Txt::validateCache(source, cache, sourceSize), Txt::CacheStatus::Unavailable);
  HalFileTest::failAbsenceChecks = false;
}
