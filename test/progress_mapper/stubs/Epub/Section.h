#pragma once
#include <Epub.h>
#include <Epub/SectionAnchorMap.h>
#include <Epub/SectionCacheHeader.h>
#include <GfxRenderer.h>

#include <memory>
#include <optional>
#include <string>
inline sectionCache::LoadResult testSectionStatus = sectionCache::LoadResult::Loaded;
inline int testSectionLookups = 0;
inline bool testSectionReadFailure = false;
class Section {
 public:
  Section(const std::shared_ptr<Epub>&, int, GfxRenderer&) {}
  sectionCache::LoadResult loadSectionFileForLookup() {
    ++testSectionLookups;
    return testSectionStatus;
  }
  std::optional<uint16_t> getCachedPageCount() const { return 12; }
  std::optional<uint16_t> getPageForVisibleTextOffset(uint32_t, bool = false, bool* failure = nullptr) const {
    if (failure) *failure = testSectionReadFailure;
    return testSectionReadFailure ? std::nullopt : std::optional<uint16_t>(3);
  }
  std::optional<uint16_t> getPageForParagraphIndex(uint16_t, bool* failure = nullptr) const {
    if (failure) *failure = testSectionReadFailure;
    return testSectionReadFailure ? std::nullopt : std::optional<uint16_t>(3);
  }
  std::optional<uint16_t> getPageForListItemIndex(uint16_t, bool* failure = nullptr) const {
    if (failure) *failure = testSectionReadFailure;
    return testSectionReadFailure ? std::nullopt : std::optional<uint16_t>(3);
  }
  sectionCache::AnchorResult getPageForAnchor(const std::string&) const {
    return {sectionCache::AnchorStatus::Found, 3};
  }
};
