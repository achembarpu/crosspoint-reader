#pragma once

#include <Epub/SectionCacheHeader.h>

#include "CrossPointPosition.h"

// A changed layout needs a durable content anchor; an unavailable layout or
// source is never evidence for changing either local or remote progress.
inline bool canUseSyncPosition(const CrossPointPosition& position, sectionCache::LoadResult lookup) {
  return !position.mappingUnavailable && lookup != sectionCache::LoadResult::Unavailable &&
         (lookup != sectionCache::LoadResult::Rebuild || position.hasVisibleTextOffset);
}
