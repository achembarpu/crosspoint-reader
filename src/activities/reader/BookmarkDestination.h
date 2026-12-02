#pragma once

#include <tuple>

#include "BookmarkEntry.h"
#include "activities/ActivityResult.h"

inline bool canOpenBookmark(const BookmarkEntry& bookmark, const int spineCount) {
  return bookmark.computedSpineIndex < spineCount && !bookmark.unverifiedOwnership &&
         !bookmark.malformedImagePosition &&
         (bookmark.hasImagePosition || (bookmark.hasVisibleTextOffset && bookmark.verifiedTextPosition));
}

// Text at a shared visible offset follows the image-only pages there.
inline auto bookmarkOrderKey(const BookmarkEntry& bookmark) {
  return std::tuple{static_cast<int>(bookmark.computedSpineIndex), bookmark.visibleTextOffset,
                    !bookmark.hasImagePosition, bookmark.imageSourceOffset, bookmark.imageOccurrence};
}

inline ProgressChangeResult bookmarkDestination(const BookmarkEntry& bookmark) {
  return {
      .spineIndex = bookmark.computedSpineIndex,
      .page =
          bookmark.computedChapterProgress < bookmark.computedChapterPageCount ? bookmark.computedChapterProgress : 0,
      .hasVisibleTextOffset = bookmark.hasVisibleTextOffset,
      .visibleTextOffset = bookmark.visibleTextOffset,
      .hasImagePosition = bookmark.hasImagePosition,
      .imageSourceOffset = bookmark.imageSourceOffset,
      .imageOccurrence = bookmark.imageOccurrence,
      .imageChapterCrc = bookmark.imageChapterCrc,
      .imageChapterSize = bookmark.imageChapterSize,
  };
}
