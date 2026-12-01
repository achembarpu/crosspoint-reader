#pragma once

#include <ArduinoJson.h>
#include <vector>

#include "BookmarkEntry.h"

// A failed allocation can leave valid-looking but incomplete JSON. Build the
// whole document before opening a snapshot and reject ArduinoJson overflow.
inline bool populateBookmarkJson(JsonDocument& doc, const std::vector<BookmarkEntry>& bookmarks) {
  JsonArray arr = doc["bookmarks"].to<JsonArray>();
  for (const auto& bookmark : bookmarks) {
    if (bookmark.unverifiedOwnership) continue;
    JsonObject obj = arr.add<JsonObject>();
    obj["xpath"] = bookmark.xpath;
    obj["percentage"] = bookmark.percentage;
    obj["summary"] = bookmark.summary;
    if (!bookmark.name.empty()) obj["name"] = bookmark.name;
    obj["si"] = bookmark.computedSpineIndex;
    obj["pc"] = bookmark.computedChapterPageCount;
    obj["pp"] = bookmark.computedChapterProgress;
    if (bookmark.hasVisibleTextOffset) {
      obj["vo"] = bookmark.visibleTextOffset;
      if (bookmark.verifiedTextPosition) obj["ta"] = true;
    }
    if (bookmark.synced) obj["sy"] = true;
    if (bookmark.hasImagePosition) {
      obj["io"] = bookmark.imageSourceOffset;
      obj["ii"] = bookmark.imageOccurrence;
      obj["ic"] = bookmark.imageChapterCrc;
      obj["iz"] = bookmark.imageChapterSize;
    }
  }
  return !doc.overflowed();
}
