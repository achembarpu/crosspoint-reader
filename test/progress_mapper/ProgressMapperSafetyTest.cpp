#include <Epub/Section.h>
#include <ProgressMapper.h>
#include <SyncPositionGuard.h>
#include <gtest/gtest.h>

namespace {
std::shared_ptr<Epub> book() {
  return std::make_shared<Epub>(
      std::vector<std::string>{"<html><body><p>First line with useful words.</p>"
                               "<p>Second paragraph survives repagination.</p></body></html>"});
}
}  // namespace

TEST(ProgressMapperSafety, UnavailableSectionStopsApproximationAndBothSyncDirections) {
  GfxRenderer renderer;
  auto epub = book();
  testSectionStatus = sectionCache::LoadResult::Unavailable;
  testSectionLookups = 0;
  const auto mapped =
      ProgressMapper::toCrossPoint(epub, {"/body/DocFragment[1]/body/p[2]/text()[1].4", 0.8f}, renderer, 0, 100);
  EXPECT_EQ(testSectionLookups, 1);
  EXPECT_TRUE(mapped.mappingUnavailable);
  EXPECT_FALSE(mapped.hasMappedPage);
  int localWrites = 0, remoteWrites = 0;
  if (canUseSyncPosition(mapped, testSectionStatus)) {
    ++localWrites;
    ++remoteWrites;
  }
  EXPECT_EQ(localWrites, 0);
  EXPECT_EQ(remoteWrites, 0);
  KOReaderRichPosition rich{};
  rich.spineIndex = 0;
  rich.pageNumber = 7;
  rich.totalPages = 12;
  const auto richMapped = ProgressMapper::fromRichPosition(epub, rich, renderer, true);
  ASSERT_TRUE(richMapped);
  EXPECT_TRUE(richMapped->mappingUnavailable);
}

TEST(ProgressMapperSafety, ChangedSectionCanSyncOnlyAfterRecoveringContentAnchor) {
  GfxRenderer renderer;
  auto epub = book();
  testSectionStatus = sectionCache::LoadResult::Rebuild;
  const auto mapped =
      ProgressMapper::toCrossPoint(epub, {"/body/DocFragment[1]/body/p[2]/text()[1].4", 0.8f}, renderer, 0, 100);
  EXPECT_FALSE(mapped.mappingUnavailable);
  EXPECT_TRUE(mapped.hasVisibleTextOffset);
  EXPECT_TRUE(canUseSyncPosition(mapped, testSectionStatus));
  CrossPointPosition pageOnly{};
  pageOnly.spineIndex = 0;
  pageOnly.pageNumber = 7;
  EXPECT_FALSE(canUseSyncPosition(pageOnly, testSectionStatus));
  testSectionStatus = sectionCache::LoadResult::Loaded;
  EXPECT_TRUE(canUseSyncPosition(pageOnly, testSectionStatus));
}

TEST(ProgressMapperSafety, ReadFailureAfterSelectionDoesNotBecomeAnEstimate) {
  GfxRenderer renderer;
  auto epub = book();
  testSectionStatus = sectionCache::LoadResult::Loaded;
  testSectionReadFailure = true;
  const auto mapped =
      ProgressMapper::toCrossPoint(epub, {"/body/DocFragment[1]/body/p[2]/text()[1].4", 0.8f}, renderer, 0, 100);
  testSectionReadFailure = false;
  EXPECT_TRUE(mapped.mappingUnavailable);
  EXPECT_FALSE(canUseSyncPosition(mapped, testSectionStatus));
}
