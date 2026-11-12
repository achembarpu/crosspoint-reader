#include <HalStorage.h>
#include <gtest/gtest.h>

#include <cstdlib>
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
    EXPECT_TRUE(cache.load());
    const size_t loaded = heap::live;
    for (int i = 0; i < spineCount; i++) EXPECT_EQ(cache.getCumulativeSize(i), cumulative[i]) << "spine " << i;
    EXPECT_EQ(heap::live, loaded) << spineCount << " chapters";
    heap::counting = false;
    resident[spineCount == 5000] = loaded;
  }
  EXPECT_LE(resident[1], resident[0] + 1024) << "30 chapters: " << resident[0] << " B";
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
  ASSERT_TRUE(cache.load());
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
  ASSERT_TRUE(cache.load());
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
  ASSERT_TRUE(cache.load());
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
    ASSERT_TRUE(scanned.load() && cache.load());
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
  ASSERT_TRUE(cache.load());
  EXPECT_EQ(cache.getTocEntry(0).title, "Cap\xC3\xADtulo 1 caf\xC3\xA9");
}
