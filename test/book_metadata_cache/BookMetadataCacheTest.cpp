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
int failNothrowArrayAfter = -1;
bool failNextNothrowObject = false;
int failIndexIo = 0;
size_t live = 0;
size_t allocations = 0;
size_t peak = 0;
size_t liveAtReplace = 0;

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
void* operator new(const size_t size, const std::nothrow_t&) noexcept {
  if (heap::failNextNothrowObject) {
    heap::failNextNothrowObject = false;
    return nullptr;
  }
  if (heap::failIndexIo) {
    HalFileTest::failNextRead = heap::failIndexIo == 1;
    HalFileTest::failNextSeek = heap::failIndexIo == 2;
    heap::failIndexIo = 0;
  }
  return heap::allocate(size);
}
void* operator new[](const size_t size, const std::nothrow_t&) noexcept {
  if (heap::failNothrowArrayAfter == 0) {
    heap::failNothrowArrayAfter = -1;
    return nullptr;
  }
  if (heap::failNothrowArrayAfter > 0) --heap::failNothrowArrayAfter;
  return heap::allocate(size);
}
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
  std::filesystem::create_directories(dir);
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

TEST(BookMetadataCacheIndex, MatchesLinearFallbackAndPreservesFirstDuplicate) {
  const ScopedTempDir testDir;
  std::string baseline;
  for (const bool failAllocation : {false, true}) {
    const auto dir = (testDir.path() / "cache").string() + (failAllocation ? "_fallback" : "_indexed");
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    zipEntrySizes.clear();
    const std::string unicodeHref = std::string(63, 'x') + "\xe2\x82\xac.xhtml";
    BookMetadataCache writer(dir);
    ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
    for (int i = 0; i < 40; ++i) {
      const auto href = (i == 5 || i == 30) ? unicodeHref : chapterHref(i);
      zipEntrySizes[href] = 1000 + i;
      writer.createSpineEntry(href);
    }
    ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
    // Parsing must not allocate the optional index while decompression is live.
    heap::failNextNothrowObject = true;
    writer.createTocEntry("duplicate", unicodeHref, "", 1);
    writer.createTocEntry("last", chapterHref(39), "", 1);
    writer.createTocEntry("missing", "missing.xhtml", "", 1);
    for (int i = 0; i < 5; ++i) writer.createTocEntry("chapter", chapterHref(i), "", 1);
    ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
    EXPECT_TRUE(heap::failNextNothrowObject);
    heap::failNextNothrowObject = failAllocation;
    ASSERT_TRUE(writer.buildBookBin("book.epub", {}));
    EXPECT_FALSE(heap::failNextNothrowObject);
    BookMetadataCache reader(dir);
    ASSERT_EQ(reader.load(), BookMetadataCache::LoadResult::Loaded);
    EXPECT_EQ(reader.getTocEntry(0).spineIndex, 5);
    EXPECT_EQ(reader.getTocEntry(1).spineIndex, 39);
    EXPECT_EQ(reader.getTocEntry(2).spineIndex, -1);
    std::ifstream in(dir + "/book.bin", std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (!failAllocation)
      baseline = bytes;
    else
      EXPECT_EQ(bytes, baseline);
  }
}

TEST(BookMetadataCacheIndex, SlabBoundariesAndAllocationFailuresMatchLinearScan) {
  const ScopedTempDir testDir;
  for (const int count : {255, 256, 257, 5000}) {
    std::string expected;
    for (const int failure : (count == 257 ? std::vector<int>{-1, 0, 1, 2, 3, 4, 5, 6} : std::vector<int>{-1, 0})) {
      const auto dir = (testDir.path() / "cache").string() + "_" + std::to_string(count) + "_" + std::to_string(failure);
      std::filesystem::remove_all(dir);
      std::filesystem::create_directories(dir);
      zipEntrySizes.clear();
      BookMetadataCache writer(dir);
      ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
      for (int i = 0; i < count; ++i) {
        const auto href = chapterHref(i == count - 1 ? 5 : i);
        zipEntrySizes[href] = 1000 + i;
        writer.createSpineEntry(href);
      }
      ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
      for (int i : {0, 5, 254, 255, count - 1, 1, 2, 3})
        writer.createTocEntry("chapter", chapterHref(i == count - 1 ? 5 : i), "", 1);
      if (count == 257) {
        for (int i = count - 1; i >= 0; --i)
          writer.createTocEntry("reverse", chapterHref(i == count - 1 ? 5 : i), "", 1);
      }
      ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
      // Three stream buffers and, for the dense case, the TOC map precede the index.
      const int denseAllocations = count == 257 ? 1 + (count + 255) / 256 : 0;
      heap::failNothrowArrayAfter = failure >= 0 ? 3 + denseAllocations + failure : -1;
      const bool checkRelease = count == 5000 && failure == -1;
      if (checkRelease) {
        heap::live = heap::liveAtReplace = 0;
        heap::counting = true;
        HalFileTest::onReplaceFile = [] { heap::liveAtReplace = heap::live; };
      }
      const bool built = writer.buildBookBin("book.epub", {});
      if (checkRelease) {
        HalFileTest::onReplaceFile = nullptr;
        heap::counting = false;
        EXPECT_GT(heap::liveAtReplace, 0u);
        EXPECT_LT(heap::liveAtReplace, 20000u);  // only the buffered streams remain
      }
      ASSERT_TRUE(built);
      EXPECT_EQ(heap::failNothrowArrayAfter, -1);
      std::ifstream in(dir + "/book.bin", std::ios::binary);
      const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
      ASSERT_FALSE(bytes.empty());
      if (failure == -1)
        expected = bytes;
      else
        EXPECT_EQ(bytes, expected);
      std::filesystem::remove_all(dir);
    }
  }
}

TEST(BookMetadataCacheIndex, DenseMapAllocationFailurePreservesOldCacheAndCanRetry) {
  const ScopedTempDir testDir;
  constexpr int spineCount = 513;
  for (int failure = 0; failure < 4; ++failure) {
    const auto dir = (testDir.path() / "cache").string() + "_" + std::to_string(failure);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    zipEntrySizes.clear();
    BookMetadataCache writer(dir);
    ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
    for (int i = 0; i < spineCount; ++i) {
      zipEntrySizes[chapterHref(i)] = 1000;
      writer.createSpineEntry(chapterHref(i));
    }
    ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
    for (int i = 0; i < 257; ++i) writer.createTocEntry("chapter", chapterHref(i), "", 1);
    ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
    std::ofstream(dir + "/book.bin", std::ios::binary) << "old book";
    std::ofstream(dir + "/progress.bin", std::ios::binary) << "saved position";

    // Fail the slab table or one of its three data slabs, after the stream buffers.
    heap::failNothrowArrayAfter = 3 + failure;
    EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
    EXPECT_EQ(heap::failNothrowArrayAfter, -1);
    std::ifstream book(dir + "/book.bin", std::ios::binary);
    std::ifstream progress(dir + "/progress.bin", std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(book), {}), "old book");
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(progress), {}), "saved position");
    EXPECT_FALSE(std::filesystem::exists(dir + "/book.bin.tmp"));

    ASSERT_TRUE(writer.buildBookBin("book.epub", {}));
    BookMetadataCache reader(dir);
    ASSERT_EQ(reader.load(), BookMetadataCache::LoadResult::Loaded);
    EXPECT_EQ(reader.getSpineEntry(0).tocIndex, 0);
    EXPECT_EQ(reader.getSpineEntry(255).tocIndex, 255);
    EXPECT_EQ(reader.getSpineEntry(256).tocIndex, 256);
    EXPECT_EQ(reader.getSpineEntry(512).tocIndex, 256);
  }
}

TEST(BookMetadataCacheIndex, LookupReadOrSeekFailurePreservesExistingBookAndProgress) {
  const ScopedTempDir testDir;
  for (const bool failSeek : {false, true}) {
    const auto dir = (testDir.path() / "cache").string() + (failSeek ? "_seek" : "_read");
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    BookMetadataCache writer(dir);
    ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
    for (int i = 0; i < 400; ++i) writer.createSpineEntry(chapterHref(i));
    ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
    for (int i = 0; i < 8; ++i) writer.createTocEntry("chapter", chapterHref(i), "", 1);
    ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
    std::ofstream(dir + "/book.bin", std::ios::binary) << "old book";
    std::ofstream(dir + "/progress.bin", std::ios::binary) << "saved position";
    heap::failIndexIo = failSeek ? 2 : 1;
    EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
    EXPECT_EQ(heap::failIndexIo, 0);
    std::ifstream book(dir + "/book.bin", std::ios::binary);
    std::ifstream progress(dir + "/progress.bin", std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(book), {}), "old book");
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(progress), {}), "saved position");
  }
}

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
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string() + "/missing/parents";
  std::filesystem::remove_all((testDir.path() / "cache").string());
  BookMetadataCache cache(dir);
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Rebuild);
  HalFileTest::failAbsenceChecks = true;
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable);
  HalFileTest::failAbsenceChecks = false;
}

TEST(BookMetadataCacheReader, FailedLoadPreservesFilesAndRetries) {
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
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
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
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
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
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

TEST(BookMetadataCacheReader, ChapterWindowAllocationFailurePreservesFilesAndCanRetry) {
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
  buildBook(dir, 3);
  BookMetadataCache cache(dir);
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  ASSERT_TRUE(cache.closeReadFile());

  const auto sizes = buildBook(dir, 500);
  std::ofstream(dir + "/progress.bin", std::ios::binary) << "saved position";
  const auto readFile = [](const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const std::string book = readFile(dir + "/book.bin");
  heap::failNothrowArrayAfter = 0;
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Unavailable);
  EXPECT_EQ(heap::failNothrowArrayAfter, -1);
  EXPECT_FALSE(cache.isLoaded());
  EXPECT_EQ(readFile(dir + "/book.bin"), book);
  EXPECT_EQ(readFile(dir + "/progress.bin"), "saved position");

  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  EXPECT_EQ(cache.getCumulativeSize(499), sizes[499]);
  // A later load of the same-sized book reuses the allocated window array.
  heap::failNothrowArrayAfter = 0;
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  EXPECT_EQ(heap::failNothrowArrayAfter, 0);
  heap::failNothrowArrayAfter = -1;
  EXPECT_EQ(cache.getCumulativeSize(499), sizes[499]);
}

TEST(BookMetadataCacheWriter, FailedAndInterruptedReplacementPreservesProgressAndCanRetry) {
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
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

  // A corrupt TOC length must not replace valid metadata or reading progress.
  const std::string tocPath = dir + "/toc.bin.tmp";
  const std::string tocOriginal = readFile(tocPath);
  {
    std::fstream toc(tocPath, std::ios::in | std::ios::out | std::ios::binary);
    const uint32_t invalidLength = UINT32_MAX;
    toc.write(reinterpret_cast<const char*>(&invalidLength), sizeof(invalidLength));
  }
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  EXPECT_EQ(readFile(dir + "/book.bin"), original);
  EXPECT_EQ(readFile(dir + "/progress.bin"), progress);
  {
    std::ofstream toc(tocPath, std::ios::binary | std::ios::trunc);
    toc.write(tocOriginal.data(), static_cast<std::streamsize>(tocOriginal.size()));
  }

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
  const ScopedTempDir testDir;
  const auto sizes = buildBook((testDir.path() / "cache").string(), 100);
  BookMetadataCache cache((testDir.path() / "cache").string());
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
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
  buildBook(dir, 3);
  std::ofstream(dir + "/progress.bin") << "saved position";
  const auto readFile = [](const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const std::string original = readFile(dir + "/book.bin");
  const std::string progress = readFile(dir + "/progress.bin");
  {
    BookMetadataCache writer(dir);
    ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
    for (int i = 0; i < 400; ++i) writer.createSpineEntry(chapterHref(i));
    ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
    writer.createTocEntry("Chapter 0", chapterHref(0), "", 1);
    HalFileTest::failNextClose = true;
    EXPECT_FALSE(writer.endTocPass());
    EXPECT_EQ(readFile(dir + "/book.bin"), original);
    EXPECT_EQ(readFile(dir + "/progress.bin"), progress);
  }
  {
    BookMetadataCache writer(dir);
    ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
    for (int i = 0; i < 400; ++i) writer.createSpineEntry(chapterHref(i));
    ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
    for (int i = 0; i < 8; ++i) writer.createTocEntry("chapter", chapterHref(i), "", 1);
    ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
    HalFileTest::failNextSeek = true;
    EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
    HalFileTest::failNextRead = true;
    EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
    zipFindFails = true;
    EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
    EXPECT_EQ(readFile(dir + "/book.bin"), original);
    EXPECT_EQ(readFile(dir + "/progress.bin"), progress);
  }
}

TEST(BookMetadataCacheWriter, SmallTocReadFailurePreventsPublication) {
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
  buildBook(dir, 3);
  BookMetadataCache writer(dir);
  ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
  writer.createSpineEntry(chapterHref(0));
  ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
  writer.createTocEntry("Chapter 0", chapterHref(0), "", 1);
  ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
  HalFileTest::failNextRead = true;
  EXPECT_FALSE(writer.buildBookBin("book.epub", {}));
  BookMetadataCache cache(dir);
  EXPECT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
}

TEST(BookMetadataCacheReader, TargetedFieldsMatchFullEntriesAndAvoidUnusedStrings) {
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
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

TEST(BookMetadataCacheReader, RemovesSoftHyphensFromNewAndExistingTocTitles) {
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string legacy =
      "Ca\xC2\xAD"
      "fe\xC2\xAD\xCC\x81";
  const std::string placeholder(legacy.size(), 'X');
  const std::string expected = "Caf\xC3\xA9";
  zipEntrySizes.clear();
  zipEntrySizes[chapterHref(0)] = 1000;
  BookMetadataCache writer(dir);
  ASSERT_TRUE(writer.beginWrite() && writer.beginContentOpfPass());
  writer.createSpineEntry(chapterHref(0));
  ASSERT_TRUE(writer.endContentOpfPass() && writer.beginTocPass());
  writer.createTocEntry(legacy, chapterHref(0), "", 1);
  writer.createTocEntry(placeholder, chapterHref(0), "", 1);
  ASSERT_TRUE(writer.endTocPass() && writer.endWrite());
  ASSERT_TRUE(writer.buildBookBin("book.epub", {}));

  // Model a v10 cache written before this fix without changing its offsets.
  const auto path = std::filesystem::path(dir) / "book.bin";
  std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
  ASSERT_TRUE(file);
  const std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  const auto pos = bytes.find(placeholder);
  ASSERT_NE(pos, std::string::npos);
  ASSERT_EQ(bytes.find(placeholder, pos + 1), std::string::npos);
  file.clear();
  file.seekp(static_cast<std::streamoff>(pos));
  file.write(legacy.data(), static_cast<std::streamsize>(legacy.size()));
  file.close();

  BookMetadataCache cache(dir);
  ASSERT_EQ(cache.load(), BookMetadataCache::LoadResult::Loaded);
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ(cache.getTocTitle(i), expected);
    EXPECT_EQ(cache.getTocEntry(i).title, expected);
  }
  std::ifstream saved(path, std::ios::binary);
  const std::string after{std::istreambuf_iterator<char>(saved), std::istreambuf_iterator<char>()};
  EXPECT_NE(after.find(legacy), std::string::npos);  // Reading did not rewrite the v10 cache.
}

TEST(BookMetadataCacheReader, TargetedReadsRejectTruncatedEntriesAndRetryFailedSeeks) {
  const ScopedTempDir testDir;
  const std::string dir = (testDir.path() / "cache").string();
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
  for (const int spineCount : {1, 31, 32, 33, 100, 5000}) {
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


TEST(BookMetadataProgress, UsesBoundedCheckedSpineEntries) {
  const ScopedTempDir testDir;
  for (const int count : {1, 32, 100, 5000}) {
    const auto dir = (testDir.path() / "cache").string() + std::to_string(count);
    const auto totals = buildBook(dir, count);
    const int spine = count / 2;
    BookMetadataCache::ProgressSnapshot result;
    HalFileTest::readCalls = HalFileTest::readBytes = 0;
    ASSERT_TRUE(BookMetadataCache::readProgressSnapshot(dir, spine, result));
    EXPECT_EQ(result.spineCount, count);
    EXPECT_EQ(result.previous, spine ? totals[spine - 1] : 0u);
    EXPECT_EQ(result.current, totals[spine]);
    EXPECT_EQ(result.total, totals.back());
    EXPECT_LE(HalFileTest::readCalls, 32u);
    EXPECT_LE(HalFileTest::readBytes, 128u);
    ASSERT_TRUE(BookMetadataCache::readProgressSnapshot(dir, count, result));
    EXPECT_EQ(result.previous, totals.back());
    EXPECT_EQ(result.current, totals.back());
    EXPECT_FALSE(BookMetadataCache::readProgressSnapshot(dir, count + 1, result));
    EXPECT_FALSE(BookMetadataCache::readProgressSnapshot(dir, -1, result));
  }
}

TEST(BookMetadataProgress, RejectsTruncatedAndCorruptRelevantMetadata) {
  const ScopedTempDir testDir;
  const auto dir = (testDir.path() / "cache").string();
  buildBook(dir, 100);
  const auto path = dir + "/book.bin";
  std::ifstream input(path, std::ios::binary);
  const std::string original((std::istreambuf_iterator<char>(input)), {});
  ASSERT_GT(original.size(), 100u);
  const auto read32 = [](const std::string& data, size_t offset) {
    uint32_t value = 0;
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
  };
  const auto store32 = [](std::string& data, size_t offset, uint32_t value) {
    std::memcpy(data.data() + offset, &value, sizeof(value));
  };
  const uint32_t lut = read32(original, 1);
  const uint32_t current = read32(original, lut + 50 * 4);
  const uint32_t previous = read32(original, lut + 49 * 4);
  const uint32_t last = read32(original, lut + 99 * 4);
  const auto cumulativeOffset = [&](uint32_t entry) { return entry + 4 + read32(original, entry); };
  const auto check = [&](std::string data) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(data.data(), data.size());
    output.close();
    BookMetadataCache::ProgressSnapshot result{9, 8, 7, 6};
    EXPECT_FALSE(BookMetadataCache::readProgressSnapshot(dir, 50, result));
    EXPECT_EQ(result.spineCount, 9u);
    EXPECT_EQ(result.previous, 8u);
    EXPECT_EQ(result.current, 7u);
    EXPECT_EQ(result.total, 6u);
  };
  check(original.substr(0, lut + 50 * 4 + 2));
  auto corrupt = original;
  store32(corrupt, lut + 50 * 4, 1);
  check(corrupt);
  corrupt = original;
  store32(corrupt, lut + 51 * 4, current + 10);
  check(corrupt);
  corrupt = original;
  store32(corrupt, cumulativeOffset(previous), UINT32_MAX);
  check(corrupt);
  corrupt = original;
  store32(corrupt, cumulativeOffset(current), UINT32_MAX);
  check(corrupt);
  corrupt = original;
  store32(corrupt, cumulativeOffset(last), 0);
  check(corrupt);
}

TEST(BookMetadataProgress, EveryRequiredReadAndCloseFailureIsUnavailable) {
  const ScopedTempDir testDir;
  const auto dir = (testDir.path() / "cache").string();
  buildBook(dir, 100);
  BookMetadataCache::ProgressSnapshot result;
  HalFileTest::readCalls = 0;
  HalFileTest::seekCalls = 0;
  ASSERT_TRUE(BookMetadataCache::readProgressSnapshot(dir, 50, result));
  const size_t reads = HalFileTest::readCalls;
  const size_t seeks = HalFileTest::seekCalls;
  for (size_t i = 0; i < reads; ++i) {
    SCOPED_TRACE(i);
    HalFileTest::readsBeforeFailure = static_cast<int>(i);
    result = {9, 8, 7, 6};
    EXPECT_FALSE(BookMetadataCache::readProgressSnapshot(dir, 50, result));
    EXPECT_EQ(result.spineCount, 9u);
    EXPECT_EQ(result.total, 6u);
  }
  for (size_t i = 0; i < seeks; ++i) {
    SCOPED_TRACE(i);
    HalFileTest::seeksBeforeFailure = static_cast<int>(i);
    result = {9, 8, 7, 6};
    EXPECT_FALSE(BookMetadataCache::readProgressSnapshot(dir, 50, result));
    EXPECT_EQ(result.spineCount, 9u);
    EXPECT_EQ(result.total, 6u);
  }
  HalFileTest::failNextOpen = true;
  EXPECT_FALSE(BookMetadataCache::readProgressSnapshot(dir, 50, result));
  HalFileTest::failNextClose = true;
  EXPECT_FALSE(BookMetadataCache::readProgressSnapshot(dir, 50, result));
}
