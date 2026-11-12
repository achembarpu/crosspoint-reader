#include <HalStorage.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <vector>

#include "Epub/BookMetadataCache.h"
#include "ZipFile.h"
#include "test/ScopedTempDir.h"

// Counting allocator: heap bytes allocated while `counting` is set and not yet freed.
namespace heap {
bool counting = false;
size_t live = 0;
size_t allocations = 0;
size_t peak = 0;

struct alignas(std::max_align_t) Header {
  size_t size;
  bool counted;
};

void* allocate(const size_t size) {
  auto* header = static_cast<Header*>(std::malloc(sizeof(Header) + size));
  if (!header) return nullptr;
  header->size = size;
  header->counted = counting;
  if (counting) {
    live += size;
    peak = std::max(peak, live);
    ++allocations;
  }
  return header + 1;
}

void release(void* p) {
  if (!p) return;
  auto* header = static_cast<Header*>(p) - 1;
  if (header->counted) live -= header->size;
  std::free(header);
}
}  // namespace heap

void* operator new(const size_t size) {
  void* p = heap::allocate(size);
  if (!p) throw std::bad_alloc();
  return p;
}
void* operator new[](const size_t size) { return operator new(size); }
void* operator new(const size_t size, const std::nothrow_t&) noexcept { return heap::allocate(size); }
void* operator new[](const size_t size, const std::nothrow_t&) noexcept { return heap::allocate(size); }
void operator delete(void* p) noexcept { heap::release(p); }
void operator delete[](void* p) noexcept { heap::release(p); }
void operator delete(void* p, size_t) noexcept { heap::release(p); }
void operator delete[](void* p, size_t) noexcept { heap::release(p); }

namespace {

std::string chapterHref(const int i) { return "OEBPS/Text/chapter" + std::to_string(i) + ".xhtml"; }
// Empty chapters, some across the window edge at item 32, give equal running totals.
uint32_t chapterBytes(const int i) {
  return (i % 37 == 5 || (i >= 30 && i < 35)) ? 0 : 1500 + static_cast<uint32_t>(i) * 7919 % 30000;
}

// Writes book.bin through the cache's own writer; returns every chapter's cumulative size.
std::vector<uint32_t> buildBook(const std::string& dir, const int spineCount) {
  zipEntrySizes.clear();
  std::vector<uint32_t> cumulative;
  for (int i = 0; i < spineCount; i++) {
    zipEntrySizes[chapterHref(i)] = chapterBytes(i);
    cumulative.push_back((i > 0 ? cumulative.back() : 0) + chapterBytes(i));
  }
  BookMetadataCache cache(dir);
  EXPECT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
  for (int i = 0; i < spineCount; i++) cache.createSpineEntry(chapterHref(i));
  EXPECT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
  for (int i = 0; i < spineCount; i++) cache.createTocEntry("Chapter " + std::to_string(i), chapterHref(i), "", 1);
  EXPECT_TRUE(cache.endTocPass() && cache.endWrite());
  EXPECT_TRUE(cache.buildBookBin("book.epub", {}));
  EXPECT_TRUE(cache.cleanupTmpFiles());
  return cumulative;
}

}  // namespace

// A loaded book must not hold heap per chapter: 5,000 chapters may hold at most 1 KB more than 30.
TEST(BookMetadataCacheHeap, ResidentHeapDoesNotGrowWithSpineCount) {
  size_t resident[2] = {};
  for (const int spineCount : {30, 5000}) {
    const ScopedTempDir tempDir;
    const auto cacheDir = tempDir.path().string();
    const std::vector<uint32_t> cumulative = buildBook(cacheDir, spineCount);
    BookMetadataCache cache(cacheDir);
    heap::live = 0;
    heap::counting = true;
    EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
    const size_t loaded = heap::live;
    for (int i = 0; i < spineCount; i++) EXPECT_EQ(cache.getCumulativeSize(i), cumulative[i]) << "spine " << i;
    EXPECT_EQ(heap::live, loaded) << spineCount << " chapters";
    heap::counting = false;
    resident[spineCount == 5000] = loaded;
  }
  EXPECT_LE(resident[1], resident[0] + 1024) << "30 chapters: " << resident[0] << " B";
}

TEST(BookMetadataCacheReader, MissingCacheRequiresProvenAbsence) {
  const std::string dir = cacheDir() + "/missing/parents";
  std::filesystem::remove_all(cacheDir());
  BookMetadataCache cache(dir);
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Rebuild);
  HalFileTest::failAbsenceChecks = true;
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable);
  HalFileTest::failAbsenceChecks = false;
}

TEST(BookMetadataCacheReader, FailedLoadPreservesFilesAndRetries) {
  const std::string dir = cacheDir();
  const auto sizes = buildBook(dir, 100);
  std::filesystem::create_directories(dir + "/sections");
  {
    std::ofstream(dir + "/progress.bin", std::ios::binary) << "saved reading position";
  }
  {
    std::ofstream(dir + "/sections/0.bin", std::ios::binary) << "saved page cache";
  }
  const auto readFile = [](const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const std::string originalBook = readFile(dir + "/book.bin");
  const std::string originalProgress = readFile(dir + "/progress.bin");
  const std::string originalSection = readFile(dir + "/sections/0.bin");
  BookMetadataCache cache(dir);
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);

  for (int failAt : {0, 1, 4, 12, 20}) {
    HalFileTest::readsBeforeFailure = failAt;
    EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable) << failAt;
    EXPECT_FALSE(cache.isLoaded());
    EXPECT_EQ(cache.getCumulativeSize(1), 0u);
    EXPECT_EQ(readFile(dir + "/book.bin"), originalBook);
    EXPECT_EQ(readFile(dir + "/progress.bin"), originalProgress);
    EXPECT_EQ(readFile(dir + "/sections/0.bin"), originalSection);
    ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
    EXPECT_EQ(cache.getCumulativeSize(99), sizes[99]);
  }
  HalFileTest::failNextSeek = true;
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable);
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  HalFileTest::failNextOpen = true;
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable);
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  EXPECT_EQ(cache.getCumulativeSize(99), sizes[99]);
}

TEST(BookMetadataCacheReader, VersionMismatchAndShortOrMalformedRecordsAreDistinguished) {
  const std::string dir = cacheDir();
  buildBook(dir, 3);
  const std::string path = dir + "/book.bin";
  std::ifstream in(path, std::ios::binary);
  const std::string original((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();
  ASSERT_FALSE(original.empty());
  const auto write = [&path](const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  };
  BookMetadataCache cache(dir);
  std::string oldVersion = original;
  oldVersion[0] ^= 0x7f;
  write(oldVersion);
  HalFileTest::failNextClose = true;
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable);
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Rebuild);
  write(original.substr(0, 1));
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable);
  std::string malformed = original;
  const size_t href = malformed.find(chapterHref(1));
  ASSERT_NE(href, std::string::npos);
  ASSERT_GE(href, sizeof(uint32_t));
  const uint32_t invalidLength = UINT32_MAX;
  std::memcpy(malformed.data() + href - sizeof(invalidLength), &invalidLength, sizeof(invalidLength));
  write(malformed);
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable);
  write(original);
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
}

TEST(BookMetadataCacheReader, CorruptSpineCountCannotAllocateWindowBeforeBoundsCheck) {
  const std::string dir = cacheDir();
  buildBook(dir, 3);
  const std::string path = dir + "/book.bin";
  {
    std::fstream out(path, std::ios::in | std::ios::out | std::ios::binary);
    const uint16_t count = UINT16_MAX;
    out.seekp(1 + sizeof(uint32_t));
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));
  }
  BookMetadataCache cache(dir);
  heap::live = heap::peak = 0;
  heap::counting = true;
  const auto result = cache.load();
  heap::counting = false;
  EXPECT_EQ(result, BookMetadataCache::LoadResult::Unavailable);
  EXPECT_LT(heap::peak, 1024u);
}

TEST(BookMetadataCacheWriter, FailedAndInterruptedReplacementPreservesProgressAndCanRetry) {
  const std::string dir = cacheDir();
  buildBook(dir, 3);
  std::filesystem::create_directories(dir + "/sections");
  {
    std::ofstream(dir + "/progress.bin") << "saved position";
  }
  {
    std::ofstream(dir + "/sections/0.bin") << "saved section";
  }
  const auto readFile = [](const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const std::string original = readFile(dir + "/book.bin");
  const std::string progress = readFile(dir + "/progress.bin");
  const std::string section = readFile(dir + "/sections/0.bin");
  BookMetadataCache writer(dir);
  ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
  for (int i = 0; i < 3; ++i) writer.createSpineEntry(chapterHref(i));
  ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
  for (int i = 0; i < 3; ++i) writer.createTocEntry("Chapter " + std::to_string(i), chapterHref(i), "", 1);
  ASSERT_TRUE(writer.endTocPass() && writer.endWrite());

  HalFileTest::failNextWrite = true;
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  HalFileTest::failNextClose = true;
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  HalFileTest::failNextRead = true;
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  HalFileTest::failNextSeek = true;
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  zipEntrySizes.erase(chapterHref(1));
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  zipEntrySizes[chapterHref(1)] = chapterBytes(1);
  zipCloseFails = true;
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(readFile(dir + "/book.bin"), original);

  // Model power loss after FAT removes the destination but before rename.
  HalFileTest::failNextReplaceAfterRemove = true;
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_FALSE(std::filesystem::exists(dir + "/book.bin"));
  EXPECT_TRUE(std::filesystem::exists(dir + "/book.bin.tmp"));
  BookMetadataCache cache(dir);
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Rebuild);
  EXPECT_EQ(readFile(dir + "/progress.bin"), progress);
  EXPECT_EQ(readFile(dir + "/sections/0.bin"), section);
  ASSERT_TRUE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  EXPECT_EQ(readFile(dir + "/progress.bin"), progress);
  EXPECT_EQ(readFile(dir + "/sections/0.bin"), section);
}

TEST(BookMetadataCacheReader, LoadingChapterSizesDoesNotAllocateEachHref) {
  const auto sizes = buildBook(cacheDir(), 100);
  BookMetadataCache cache(cacheDir());
  HalFileTest::readBytes = 0;
  heap::allocations = 0;
  heap::counting = true;
  const auto result = cache.load();
  heap::counting = false;
  const size_t bytes = HalFileTest::readBytes;
  const size_t allocations = heap::allocations;
  ASSERT_EQ(result, BookMetadataCache::LoadResult::Loaded);
  for (size_t i = 0; i < sizes.size(); ++i) EXPECT_EQ(cache.getCumulativeSize(i), sizes[i]);
  std::printf("load chapter sizes: %zu bytes, %zu allocations\n", bytes, allocations);
  EXPECT_LT(allocations, 10u);
}

TEST(BookMetadataCacheWriter, TocIndexReadFailuresPreserveOldMetadataAndProgress) {
  const std::string dir = cacheDir();
  buildBook(dir, 3);
  {
    std::ofstream(dir + "/progress.bin") << "saved position";
  }
  const auto readFile = [](const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const std::string original = readFile(dir + "/book.bin");
  const std::string progress = readFile(dir + "/progress.bin");
  BookMetadataCache writer(dir);
  ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
  for (int i = 0; i < 400; ++i) writer.createSpineEntry(chapterHref(i));
  ASSERT_TRUE(writer.endContentOpfPass());
  HalFileTest::failNextSeek = true;
  EXPECT_FALSE(writer.beginTocPass());
  HalFileTest::failNextRead = true;
  EXPECT_FALSE(writer.beginTocPass());
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  EXPECT_EQ(readFile(dir + "/progress.bin"), progress);
  ASSERT_TRUE(writer.beginTocPass());
  writer.createTocEntry("Chapter 0", chapterHref(0), "", 1);
  HalFileTest::failNextClose = true;
  EXPECT_FALSE(writer.endTocPass());
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  EXPECT_EQ(readFile(dir + "/progress.bin"), progress);
  ASSERT_TRUE(writer.beginTocPass());
  writer.createTocEntry("Chapter 0", chapterHref(0), "", 1);
  ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
  zipBatchFails = true;
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  EXPECT_EQ(readFile(dir + "/progress.bin"), progress);
}

TEST(BookMetadataCacheWriter, SmallTocScanReadFailureAbortsPass) {
  const std::string dir = cacheDir();
  buildBook(dir, 3);
  BookMetadataCache writer(dir);
  ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
  writer.createSpineEntry(chapterHref(0));
  ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
  HalFileTest::failNextRead = true;
  writer.createTocEntry("Chapter 0", chapterHref(0), "", 1);
  EXPECT_FALSE(writer.endTocPass());
  BookMetadataCache cache(dir);
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
}

TEST(BookMetadataCacheReader, TargetedFieldsMatchFullEntriesAndAvoidUnusedStrings) {
  const std::string dir = cacheDir();
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string href = std::string(200, 'h') + ".xhtml";
  const std::string secondHref = "empty.xhtml";
  const std::string thirdHref = "unicode.xhtml";
  const std::string title(96, 't');
  const std::string anchor(160, 'a');
  zipEntrySizes.clear();
  zipEntrySizes[href] = 123;
  zipEntrySizes[secondHref] = 0;
  zipEntrySizes[thirdHref] = 0;
  BookMetadataCache writer(dir);
  ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
  writer.createSpineEntry(href);
  writer.createSpineEntry(secondHref);
  writer.createSpineEntry(thirdHref);
  ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
  writer.createTocEntry(title, href, anchor, 1);
  writer.createTocEntry("", secondHref, "", 1);
  writer.createTocEntry("日本語の章", thirdHref, "", 1);
  ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
  ASSERT_TRUE(writer.buildBookBin("book.epub", {}));

  BookMetadataCache cache(dir);
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  HalFileTest::readBytes = 0;
  heap::allocations = 0;
  heap::counting = true;
  const auto spine = cache.getSpineEntry(0);
  const auto toc = cache.getTocEntry(spine.tocIndex);
  heap::counting = false;
  const size_t originalBytes = HalFileTest::readBytes;
  const size_t originalAllocations = heap::allocations;
  ASSERT_EQ(toc.title, title);
  HalFileTest::readBytes = 0;
  heap::allocations = 0;
  heap::counting = true;
  const int index = cache.getSpineTocIndex(0);
  const std::string targetedTitle = cache.getTocTitle(index);
  heap::counting = false;
  const size_t targetedBytes = HalFileTest::readBytes;
  const size_t targetedAllocations = heap::allocations;
  EXPECT_EQ(index, spine.tocIndex);
  EXPECT_EQ(targetedTitle, toc.title);
  EXPECT_LT(targetedBytes, originalBytes);
  EXPECT_LT(targetedAllocations, originalAllocations);
  for (int i = 1; i < 3; ++i) {
    const auto fullSpine = cache.getSpineEntry(i);
    EXPECT_EQ(cache.getSpineTocIndex(i), fullSpine.tocIndex);
    EXPECT_EQ(cache.getTocTitle(fullSpine.tocIndex), cache.getTocEntry(fullSpine.tocIndex).title);
  }
  EXPECT_EQ(cache.getSpineTocIndex(-1), -1);
  EXPECT_EQ(cache.getSpineTocIndex(3), -1);
  EXPECT_TRUE(cache.getTocTitle(-1).empty());
  EXPECT_TRUE(cache.getTocTitle(3).empty());
  std::printf("metadata: bytes %zu -> %zu, allocations %zu -> %zu\n", originalBytes, targetedBytes, originalAllocations,
              targetedAllocations);
}

TEST(BookMetadataCacheReader, TargetedReadsRejectTruncatedEntriesAndRetryFailedSeeks) {
  const std::string dir = cacheDir();
  buildBook(dir, 3);
  BookMetadataCache cache(dir);
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  const int expected = cache.getSpineEntry(0).tocIndex;
  ASSERT_GE(expected, 0);
  HalFileTest::readBytes = 0;
  heap::allocations = 0;
  heap::counting = true;
  const auto fullSpine = cache.getSpineEntry(0);
  const auto fullToc = cache.getTocEntry(fullSpine.tocIndex);
  heap::counting = false;
  const size_t originalBytes = HalFileTest::readBytes;
  const size_t originalAllocations = heap::allocations;
  HalFileTest::readBytes = 0;
  heap::allocations = 0;
  heap::counting = true;
  const int targetedIndex = cache.getSpineTocIndex(0);
  const auto targetedTitle = cache.getTocTitle(targetedIndex);
  heap::counting = false;
  const size_t targetedBytes = HalFileTest::readBytes;
  const size_t targetedAllocations = heap::allocations;
  EXPECT_EQ(targetedIndex, fullSpine.tocIndex);
  EXPECT_EQ(targetedTitle, fullToc.title);
  EXPECT_LT(targetedBytes, originalBytes);
  EXPECT_LT(targetedAllocations, originalAllocations);
  std::printf("short metadata: bytes %zu -> %zu, allocations %zu -> %zu\n", originalBytes, targetedBytes,
              originalAllocations, targetedAllocations);
  HalFileTest::failNextSeek = true;
  EXPECT_EQ(cache.getSpineTocIndex(0), -1);
  EXPECT_EQ(cache.getSpineTocIndex(0), expected);
  HalFileTest::failNextSeek = true;
  EXPECT_TRUE(cache.getTocTitle(expected).empty());
  EXPECT_EQ(cache.getTocTitle(expected), "Chapter 0");

  const std::string path = dir + "/book.bin";
  std::ifstream in(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const size_t title = bytes.find("Chapter 0");
  ASSERT_NE(title, std::string::npos);
  in.close();
  ASSERT_GE(title, sizeof(uint32_t));
  {
    std::fstream out(path, std::ios::in | std::ios::out | std::ios::binary);
    ASSERT_TRUE(out);
    const uint32_t malformedLength = UINT32_MAX;
    out.seekp(static_cast<std::streamoff>(title - sizeof(malformedLength)));
    out.write(reinterpret_cast<const char*>(&malformedLength), sizeof(malformedLength));
    ASSERT_TRUE(out);
  }
  heap::allocations = 0;
  heap::counting = true;
  const auto malformedTitle = cache.getTocTitle(expected);
  heap::counting = false;
  EXPECT_TRUE(malformedTitle.empty());
  EXPECT_EQ(heap::allocations, 0u);
  {
    std::fstream out(path, std::ios::in | std::ios::out | std::ios::binary);
    ASSERT_TRUE(out);
    const uint32_t originalLength = 9;
    out.seekp(static_cast<std::streamoff>(title - sizeof(originalLength)));
    out.write(reinterpret_cast<const char*>(&originalLength), sizeof(originalLength));
    ASSERT_TRUE(out);
  }
  std::filesystem::resize_file(path, title + 3);
  EXPECT_TRUE(cache.getTocTitle(expected).empty());
}

// book.bin cut short inside a window: the window answers the total before it, never less.
TEST(BookMetadataCacheSizes, TruncatedWindowFallsBackToTheTotalBeforeIt) {
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  const std::vector<uint32_t> cumulative = buildBook(cacheDir, 100);
  const auto path = tempDir.path() / "book.bin";
  std::ifstream in(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const size_t href = bytes.find(chapterHref(64));
  ASSERT_NE(href, std::string::npos);
  BookMetadataCache cache(cacheDir);
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  EXPECT_EQ(cache.getCumulativeSize(0), cumulative[0]);
  std::filesystem::resize_file(path, href + chapterHref(64).size());  // just before item 64's size
  EXPECT_EQ(cache.getCumulativeSize(63), cumulative[63]);
  EXPECT_EQ(cache.getCumulativeSize(64), cumulative[63]);
  // A lookup into that window tries the refill once and keeps the fallback; the next lookup retries.
  for (int attempt = 0; attempt < 2; attempt++) {
    const int opens = Storage.readOpens;
    EXPECT_EQ(cache.getSpineIndexForSize(cumulative[70]), 95);
    EXPECT_EQ(Storage.readOpens - opens, 1) << "attempt " << attempt;
  }
}

// The lookup answers what a scan of every item answers, for every boundary, and reads at most one window.
TEST(BookMetadataCacheSizes, SpineIndexForSizeMatchesLinearScan) {
  for (const int spineCount : {100, 5000}) {
    const ScopedTempDir tempDir;
    const auto cacheDir = tempDir.path().string();
    const std::vector<uint32_t> cumulative = buildBook(cacheDir, spineCount);
    BookMetadataCache scanned(cacheDir);
    BookMetadataCache cache(cacheDir);
    ASSERT_EQ(scanned.load(), BookMetadataCache::LoadResult::Loaded);
    ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
    std::vector<uint32_t> totals;
    for (int i = 0; i < spineCount; i++) totals.push_back(scanned.getCumulativeSize(i));
    const uint32_t bookSize = cumulative.back();
    std::vector<uint32_t> targets = {0, bookSize - 1, bookSize, bookSize + 1, 0};
    for (const uint32_t total : cumulative) targets.insert(targets.end(), {total - 1, total, total + 1});
    for (const uint32_t size : targets) {
      int expected = -1;
      for (int i = 0; i < spineCount && expected < 0; i++) {
        if (totals[i] >= size) expected = i;
      }
      const int opens = Storage.readOpens;
      EXPECT_EQ(cache.getSpineIndexForSize(size), expected) << spineCount << " items, size " << size;
      EXPECT_LE(Storage.readOpens - opens, 1) << spineCount << " items, size " << size;
    }
  }
}

TEST(BookMetadataCacheSizes, CachedProgressReadsOnlyRequiredSpines) {
  for (const int count : {30, 5000}) {
    const ScopedTempDir tempDir;
    const auto dir = tempDir.path().string();
    const auto cumulative = buildBook(dir, count);
    uint32_t before = 0, through = 0, total = 0, first = 0;
    for (const int spine : {0, 5, count - 1, count}) {
      uint16_t spineCount = 0;
      ASSERT_TRUE(BookMetadataCache::readProgressSizes(dir, spine, before, through, total, first, &spineCount));
      EXPECT_EQ(spineCount, count);
      EXPECT_EQ(first, cumulative.front());
      EXPECT_EQ(total, cumulative.back());
      EXPECT_EQ(before, spine ? cumulative[spine - 1] : 0);
      EXPECT_EQ(through, cumulative[std::min(spine, count - 1)]);
    }
    EXPECT_FALSE(BookMetadataCache::readProgressSizes(dir, count + 1, before, through, total, first));
    std::filesystem::resize_file(tempDir.path() / "book.bin", 8);
    EXPECT_FALSE(BookMetadataCache::readProgressSizes(dir, 0, before, through, total, first));
  }
}

// A nav title with soft hyphens (Calibre adds them to every HTML file) is stored without them.
TEST(BookMetadataCacheToc, TitleIsStoredWithoutSoftHyphens) {
  const ScopedTempDir tempDir;
  zipEntrySizes.clear();
  zipEntrySizes[chapterHref(0)] = 1000;
  BookMetadataCache cache(tempDir.path().string());
  ASSERT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
  cache.createSpineEntry(chapterHref(0));
  ASSERT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
  cache.createTocEntry(
      "\xC2\xAD"
      "Ca\xC2\xADp\xC3\xADtu\xC2\xADlo 1\xC2\xAD"
      // A soft hyphen between a letter and its combining mark must not stop them composing.
      " caf"
      "e\xC2\xAD\xCC\x81",
      chapterHref(0), "", 1);
  ASSERT_TRUE(cache.endTocPass() && cache.endWrite());
  ASSERT_TRUE(cache.buildBookBin("book.epub", {}));
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  EXPECT_EQ(cache.getTocEntry(0).title, "Cap\xC3\xADtulo 1 caf\xC3\xA9");
}
