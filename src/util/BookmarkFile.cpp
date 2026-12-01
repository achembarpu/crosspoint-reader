#include "BookmarkFile.h"

#include <ArduinoJson.h>
#include <BufferedFile.h>
#include <esp_rom_crc.h>
#include <HalStorage.h>
#include <Logging.h>
#include <PersistableStore.h>

#include <algorithm>
#include <cctype>

#include "BookmarkUtil.h"
#include "BookmarkSlots.h"
#include "BookmarkJson.h"

namespace {
// ArduinoJson's reader interface, bounded to one checked snapshot payload.
class BookmarkJsonReader {
 public:
  BookmarkJsonReader(HalFile& file, size_t size) : reader(file, 512), remaining(size) {}
  int read() {
    if (!remaining) return -1;
    uint8_t byte = 0;
    if (reader.read(&byte, 1) != 1) { failed = true; return -1; }
    --remaining;
    return byte;
  }
  size_t readBytes(char* out, size_t count) {
    count = std::min(count, remaining);
    const size_t got = reader.read(out, count);
    remaining -= got;
    if (got != count) failed = true;
    return got;
  }
  bool finish() {
    for (int c; (c = read()) >= 0;) if (!std::isspace(static_cast<unsigned char>(c))) return false;
    return !failed && remaining == 0;
  }
 private:
  serialization::BufferedFileReader reader;
  size_t remaining;
  bool failed = false;
};

class BookmarkJsonWriter {
 public:
  BookmarkJsonWriter(HalFile& file, uint32_t& checksum) : writer(file, 512), checksum(checksum) {}
  size_t write(uint8_t byte) { return write(&byte, 1); }
  size_t write(const uint8_t* bytes, size_t size) {
    writer.write(bytes, size);
    checksum = esp_rom_crc32_le(checksum, bytes, static_cast<uint32_t>(size));
    return size;
  }
  bool finish() { return writer.flush(); }
 private:
  serialization::BufferedFileWriter writer;
  uint32_t& checksum;
};

bool writeBookmarkJson(void* context, HalFile& file, uint32_t& checksum) {
  auto& doc = *static_cast<JsonDocument*>(context);
  BookmarkJsonWriter writer(file, checksum);
  const size_t expected = measureJson(doc);
  return serializeJson(doc, writer) == expected && writer.finish();
}
}  // namespace

namespace {
bool appendBookmarkDocument(JsonDocument& doc, std::vector<BookmarkEntry>& bookmarks, bool unverified) {
  if (doc.overflowed()) return false;
  JsonArray arr = doc["bookmarks"].as<JsonArray>();
  if (arr.isNull()) return false;
  bookmarks.reserve(arr.size());
  for (JsonObject obj : arr) {
    bookmarks.emplace_back();
    auto& bookmark = bookmarks.back();
    bookmark.unverifiedOwnership = unverified;
    bookmark.xpath = obj["xpath"] | "";
    bookmark.percentage = obj["percentage"] | static_cast<float>(0);
    bookmark.summary = obj["summary"] | "";
    bookmark.name = obj["name"] | "";
    bookmark.computedSpineIndex = obj["si"] | static_cast<uint16_t>(0);
    bookmark.computedChapterPageCount = obj["pc"] | static_cast<uint16_t>(0);
    bookmark.computedChapterProgress = obj["pp"] | static_cast<uint16_t>(0);
    if (!obj["vo"].isNull()) {
      bookmark.visibleTextOffset = obj["vo"] | static_cast<uint32_t>(0);
      bookmark.hasVisibleTextOffset = true;
      bookmark.verifiedTextPosition = obj["ta"].is<bool>() && obj["ta"].as<bool>();
    }
    const bool anyImageField = !obj["io"].isNull() || !obj["ii"].isNull() ||
                               !obj["ic"].isNull() || !obj["iz"].isNull();
    if (anyImageField) {
      if (obj["io"].is<uint32_t>() && obj["ii"].is<uint32_t>() &&
          obj["ic"].is<uint32_t>() && obj["iz"].is<uint32_t>()) {
        bookmark.hasImagePosition = true;
        bookmark.imageSourceOffset = obj["io"].as<uint32_t>();
        bookmark.imageOccurrence = obj["ii"].as<uint32_t>();
        bookmark.imageChapterCrc = obj["ic"].as<uint32_t>();
        bookmark.imageChapterSize = obj["iz"].as<uint32_t>();
      } else {
        bookmark.malformedImagePosition = true;
      }
    }
  }

  return true;
}
}  // namespace

BookmarkFile::LoadResult BookmarkFile::load(const std::string& bookPath, std::vector<BookmarkEntry>& bookmarks) {
  bookmarks.clear();
  HalStorage::ExclusiveStorage storageLock;
  bool loaded = false, warning = false, recovered = false;

  const auto ownedDir = BookmarkUtil::getOwnedBookmarksDir();
  if (Storage.exists(ownedDir.c_str())) {
    const auto path = BookmarkUtil::getOwnedBookmarkPath(bookPath);
    // The base name itself is never used by this format; do not adopt an
    // unrelated file that happens to occupy it.
    if (!Storage.isPathDefinitelyAbsent(path)) return LoadResult::Unavailable;
    JsonDocument doc;
    HalFile file;
    size_t size = 0;
    const auto status = bookmarkSlots::open(path, bookPath, file, size);
    if (status == bookmarkSlots::ReadResult::Unavailable) return LoadResult::Unavailable;
    if (status == bookmarkSlots::ReadResult::Loaded || status == bookmarkSlots::ReadResult::Recovered ||
        status == bookmarkSlots::ReadResult::LoadedWithWarning) {
      warning = status == bookmarkSlots::ReadResult::LoadedWithWarning;
      recovered = status == bookmarkSlots::ReadResult::Recovered;
      BookmarkJsonReader reader(file, size);
      const auto error = deserializeJson(doc, reader);
      if (error || doc.overflowed() || !reader.finish() || !file.close() ||
          !appendBookmarkDocument(doc, bookmarks, false)) return LoadResult::Unavailable;
      loaded = true;
    }
  } else if (!Storage.isPathDefinitelyAbsent(ownedDir)) {
    return LoadResult::Unavailable;
  }

  // The flattened legacy name can map to multiple book paths. Present its
  // contents read-only, with an explicit unverified label, and never adopt it.
  const std::string legacyDir = "/.crosspoint/bookmarks";
  if (Storage.exists(legacyDir.c_str())) {
    const auto legacyPath = BookmarkUtil::getBookmarkPath(bookPath);
    if (Storage.exists(legacyPath.c_str())) {
      JsonDocument doc;
      if (!PersistableStoreBase::readDocFromFile(legacyPath.c_str(), doc) ||
          !appendBookmarkDocument(doc, bookmarks, true)) return LoadResult::Unavailable;
      loaded = true;
    } else if (!Storage.isPathDefinitelyAbsent(legacyPath)) {
      return LoadResult::Unavailable;
    }
  } else if (!Storage.isPathDefinitelyAbsent(legacyDir)) {
    return LoadResult::Unavailable;
  }
  LOG_DBG("BKM", "Loaded %zu bookmarks", bookmarks.size());
  return warning ? LoadResult::LoadedWithWarning : recovered ? LoadResult::Recovered
                    : loaded ? LoadResult::Loaded : LoadResult::Missing;
}

bool BookmarkFile::save(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks) {
  for (const auto& bookmark : bookmarks) {
    if (bookmark.unverifiedOwnership) continue;
    if (bookmark.name.size() > BookmarkEntry::MAX_NAME_LENGTH) {
      LOG_ERR("BKM", "Bookmark name exceeds %zu bytes", BookmarkEntry::MAX_NAME_LENGTH);
      return false;
    }
    if (bookmark.malformedImagePosition) {
      LOG_ERR("BKM", "Cannot overwrite a bookmark with incomplete image identity");
      return false;
    }
  }

  HalStorage::ExclusiveStorage storageLock;
  const auto directory = BookmarkUtil::getOwnedBookmarksDir();
  if (!Storage.exists(directory.c_str()) &&
      (!Storage.isPathDefinitelyAbsent(directory) || !Storage.mkdir(directory.c_str()))) return false;
  const auto path = BookmarkUtil::getOwnedBookmarkPath(bookPath);
  if (!Storage.isPathDefinitelyAbsent(path)) return false;
  HalFile previous;
  size_t previousSize = 0;
  const auto status = bookmarkSlots::open(path, bookPath, previous, previousSize);
  if (status == bookmarkSlots::ReadResult::LoadedWithWarning) { previous.close(); return false; }
  if (status == bookmarkSlots::ReadResult::Unavailable ||
      ((status == bookmarkSlots::ReadResult::Loaded || status == bookmarkSlots::ReadResult::Recovered) &&
       !previous.close())) return false;
  JsonDocument doc;
  if (!populateBookmarkJson(doc, bookmarks)) return false;
  const size_t jsonSize = measureJson(doc);
  return bookmarkSlots::write(path, bookPath, jsonSize, writeBookmarkJson, &doc);
}
