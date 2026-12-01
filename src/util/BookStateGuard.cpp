#include "BookStateGuard.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <strings.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <functional>

#include "CrossPointState.h"
#include "RecentBooksStore.h"
#include "network/ProtectedPaths.h"
#include "util/BookmarkUtil.h"
#include "util/StoragePathUtils.h"

namespace {
constexpr size_t MAX_REFERENCE_FILE_SIZE = 16 * 1024;
constexpr size_t MAX_REFERENCE_DOCUMENT_BYTES = 8 * 1024;

// An alias or noncanonical saved spelling can refer to a different path on
// FAT. Treat it as ambiguous rather than guessing which state belongs to it.
bool canonicalReference(const char* value) {
  if (!value || value[0] != '/' || value[1] == '\0' || strstr(value, "..")) return false;
  for (const char* start = value + 1; *start;) {
    const char* slash = strchr(start, '/');
    const char* end = slash ? slash : start + strlen(start);
    if (end == start || start[0] == ' ' || end[-1] == ' ' || end[-1] == '.' || protectedpaths::isShortAlias(start, end))
      return false;
    for (const char* p = start; p < end; ++p) {
      const unsigned char c = static_cast<unsigned char>(*p);
      if (c < 0x20 || c == 0x7f || strchr("\\\"*:<>?|", c)) return false;
    }
    if (!slash) return true;
    start = slash + 1;
    if (!*start) return false;
  }
  return true;
}

bool referenceDefinitelyDiffers(const std::string& path, const char* saved) {
  if (!saved || !saved[0]) return true;
  if (!canonicalReference(saved)) return false;
  bool same = false;
  return Storage.compareFatPaths(path, saved, same) && !same;
}

// A malformed or unusually large file must fail closed without exhausting
// the heap while checking a potential background download.
class BoundedJsonAllocator final : public ArduinoJson::Allocator {
  struct alignas(std::max_align_t) Header {
    size_t size;
  };
  size_t used = 0;

 public:
  void* allocate(size_t size) override {
    if (size > MAX_REFERENCE_DOCUMENT_BYTES - used) return nullptr;
    auto* memory = static_cast<Header*>(malloc(sizeof(Header) + size));
    if (!memory) return nullptr;
    memory->size = size;
    used += size;
    return memory + 1;
  }
  void deallocate(void* ptr) override {
    if (!ptr) return;
    auto* memory = static_cast<Header*>(ptr) - 1;
    used -= memory->size;
    free(memory);
  }
  void* reallocate(void* ptr, size_t size) override {
    if (!ptr) return allocate(size);
    if (!size) {
      deallocate(ptr);
      return nullptr;
    }
    auto* memory = static_cast<Header*>(ptr) - 1;
    const size_t before = memory->size;
    if (size > MAX_REFERENCE_DOCUMENT_BYTES - (used - before)) return nullptr;
    auto* resized = static_cast<Header*>(realloc(memory, sizeof(Header) + size));
    if (!resized) return nullptr;
    resized->size = size;
    used = used - before + size;
    return resized + 1;
  }
};

class JsonFileReader {
  HalFile& file;
  uint64_t remaining;
  char buffer[128];
  size_t next = 0;
  size_t count = 0;

 public:
  bool failed = false;
  JsonFileReader(HalFile& file, uint64_t size) : file(file), remaining(size) {}
  int read() {
    if (next == count) {
      if (!remaining) return -1;
      const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, sizeof(buffer)));
      const int n = file.read(buffer, want);
      if (n <= 0 || static_cast<size_t>(n) > want) {
        failed = true;
        return -1;
      }
      next = 0;
      count = static_cast<size_t>(n);
      remaining -= count;
    }
    return static_cast<unsigned char>(buffer[next++]);
  }
  size_t readBytes(char* out, size_t size) {
    size_t n = 0;
    while (n < size) {
      const int c = read();
      if (c < 0) break;
      out[n++] = static_cast<char>(c);
    }
    return n;
  }
};

// These files also matter before their in-memory stores have loaded at boot.
// Parse only path fields and refuse unreadable, oversized or malformed files.
bool durableReferencesDiffer(const char* filename, const std::string& path, bool recent) {
  for (const char* suffix : {".tmp", ".bak"})
    if (!isPathDefinitelyAbsent(std::string(filename) + suffix)) return false;
  if (isPathDefinitelyAbsent(filename)) return true;
  HalFile file = Storage.open(filename);
  if (!file || file.isDirectory()) return false;
  const uint64_t size = file.fileSize64();
  if (!size || size > MAX_REFERENCE_FILE_SIZE) return false;
  JsonFileReader reader(file, size);
  JsonDocument filter;
  if (recent) {
    filter["books"][0]["path"] = true;
  } else {
    filter["openEpubPath"] = true;
  }
  BoundedJsonAllocator allocator;
  JsonDocument parsed(&allocator);
  const auto error = deserializeJson(parsed, reader, DeserializationOption::Filter(filter));
  bool trailingOk = true;
  for (int c = reader.read(); c >= 0; c = reader.read()) {
    if (c != ' ' && c != '\t' && c != '\n' && c != '\r') trailingOk = false;
  }
  if (!file.close() || reader.failed || !trailingOk || error || parsed.overflowed() || !parsed.is<JsonObjectConst>())
    return false;
  const auto different = [&path](JsonVariantConst value) {
    if (value.isNull()) return false;
    if (!value.is<const char*>()) return false;
    const JsonString saved = value.as<JsonString>();
    if (!saved.c_str() || strlen(saved.c_str()) != saved.size()) return false;
    return referenceDefinitelyDiffers(path, saved.c_str());
  };
  if (!recent) return different(parsed["openEpubPath"]);
  if (!parsed["books"].is<JsonArrayConst>()) return false;
  for (JsonVariantConst book : parsed["books"].as<JsonArrayConst>()) {
    if (!book.is<JsonObjectConst>()) return false;
    if (!different(book["path"])) return false;
  }
  return true;
}

bool bookStateAbsent(const std::string& path, bool allowExistingBook, bool allowExistingKey) {
  if (path.empty() || path.front() != '/' || path.find('\0') != std::string::npos ||
      !Storage.hasExactPathSpelling(path, !allowExistingBook))
    return false;
  if (allowExistingBook) {
    HalFile book = Storage.open(path.c_str());
    if (!book || book.isDirectory() || !book.close()) return false;
  } else if (!isPathDefinitelyAbsent(path)) {
    return false;
  }
  if (allowExistingKey) {
    const std::string keyPath = path + ".key";
    HalFile key = Storage.open(keyPath.c_str());
    if (!key || key.isDirectory() || !key.close() || !Storage.hasExactPathSpelling(keyPath, false)) return false;
  } else if (!isPathDefinitelyAbsent(path + ".key")) {
    return false;
  }
  for (const char* suffix : {".rights", ".key.tmp", ".rights.tmp", ".meta.json"})
    if (!isPathDefinitelyAbsent(path + suffix)) return false;
  if (APP_STATE.openEpubPath.find('\0') != std::string::npos ||
      !referenceDefinitelyDiffers(path, APP_STATE.openEpubPath.c_str()))
    return false;
  for (const auto& recent : RECENT_BOOKS.getBooks())
    if (recent.path.find('\0') != std::string::npos || !referenceDefinitelyDiffers(path, recent.path.c_str()))
      return false;
  if (isPathDefinitelyAbsent("/.crosspoint")) return true;
  HalFile root = Storage.open("/.crosspoint");
  if (!root || !root.isDirectory() || !root.close()) return false;
  if (!durableReferencesDiffer(CrossPointState::getFilePath(), path, false) ||
      !durableReferencesDiffer(RecentBooksStore::getFilePath(), path, true))
    return false;
  const std::string hash = std::to_string(std::hash<std::string>{}(path));
  for (const char* prefix : {"epub_", "txt_", "xtc_"})
    if (!isPathDefinitelyAbsent(std::string("/.crosspoint/") + prefix + hash)) return false;
  const std::string bookmarksDir = "/.crosspoint/bookmarks";
  if (!isPathDefinitelyAbsent(bookmarksDir)) {
    HalFile bookmarks = Storage.open(bookmarksDir.c_str());
    if (!bookmarks || !bookmarks.isDirectory() || !bookmarks.close()) return false;
    const std::string bookmark = BookmarkUtil::getBookmarkPath(path);
    for (const char* suffix : {"", ".tmp", ".bak", ".owner", ".0", ".1"})
      if (!isPathDefinitelyAbsent(bookmark + suffix)) return false;
  }
  const auto ownedBookmarksDir = BookmarkUtil::getOwnedBookmarksDir();
  if (!isPathDefinitelyAbsent(ownedBookmarksDir)) {
    HalFile bookmarks = Storage.open(ownedBookmarksDir.c_str());
    if (!bookmarks || !bookmarks.isDirectory() || !bookmarks.close()) return false;
    const auto bookmark = BookmarkUtil::getOwnedBookmarkPath(path);
    for (const char* suffix : {"", ".tmp", ".bak", ".owner", ".0", ".1"})
      if (!isPathDefinitelyAbsent(bookmark + suffix)) return false;
  }
  const std::string clippingsDir = "/.crosspoint/clippings";
  if (isPathDefinitelyAbsent(clippingsDir)) return true;
  HalFile clippings = Storage.open(clippingsDir.c_str());
  if (!clippings || !clippings.isDirectory() || !clippings.close()) return false;
  const std::string clipping = clippingsDir + "/epub_" + hash + ".bin";
  for (const char* suffix : {"", ".bak", ".tmp", ".deleted", ".migrate.bak"})
    if (!isPathDefinitelyAbsent(clipping + suffix)) return false;
  const std::string transactions = clippingsDir + "/.transactions";
  if (!isPathDefinitelyAbsent(transactions) &&
      !isPathDefinitelyAbsent(transactions + "/epub_" + hash + ".bin")) return false;
  return true;
}
}  // namespace

bool bookStateDefinitelyAbsent(const std::string& path) { return bookStateAbsent(path, false, false); }

bool bookStateDefinitelyAbsentExceptBook(const std::string& path) { return bookStateAbsent(path, true, false); }

bool bookStateDefinitelyAbsentExceptBookAndKey(const std::string& path) { return bookStateAbsent(path, true, true); }

ReferenceRewrite stageBookReferences(const char* path, bool recent, const std::string& source,
                                     const std::string& destination, const std::string& oldCache,
                                     const std::string& newCache, const char* stage) {
  using Result = ReferenceRewrite;
  for (const char* suffix : {".tmp", ".bak"})
    if (!isPathDefinitelyAbsent(std::string(path) + suffix)) return Result::Error;
  if (isPathDefinitelyAbsent(path)) return Result::Unchanged;

  HalFile file = Storage.open(path);
  if (!file || file.isDirectory() || !file.fileSize64() || file.fileSize64() > MAX_REFERENCE_FILE_SIZE)
    return Result::Error;
  JsonFileReader reader(file, file.fileSize64());
  BoundedJsonAllocator allocator;
  JsonDocument doc(&allocator);
  const auto error = deserializeJson(doc, reader);
  bool trailingOk = true;
  for (int c = reader.read(); c >= 0; c = reader.read())
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') trailingOk = false;
  if (!file.close() || reader.failed || !trailingOk || error || !doc.is<JsonObject>()) return Result::Error;

  bool changed = false;
  const auto rewritePath = [&](JsonVariant pathField) {
    if (!pathField.is<const char*>()) return false;
    const JsonString stored = pathField.as<JsonString>();
    if (!stored.c_str() || strlen(stored.c_str()) != stored.size()) return false;
    if (!*stored.c_str()) return true;
    if (!canonicalReference(stored.c_str())) return false;
    if (source != stored.c_str()) return referenceDefinitelyDiffers(source, stored.c_str());
    changed = true;
    return pathField.set(destination);
  };

  if (recent) {
    const auto books = doc["books"].as<JsonArray>();
    if (books.isNull()) return Result::Error;
    for (JsonObject book : books) {
      const bool moved = book["path"].is<const char*>() && source == book["path"].as<const char*>();
      if (!rewritePath(book["path"])) return Result::Error;
      if (moved) {
        const std::string cover = book["coverBmpPath"] | "";
        if (cover.size() > oldCache.size() && cover.compare(0, oldCache.size(), oldCache) == 0 &&
            cover[oldCache.size()] == '/' && !book["coverBmpPath"].set(newCache + cover.substr(oldCache.size())))
          return Result::Error;
      }
    }
  } else if (!rewritePath(doc["openEpubPath"])) {
    return Result::Error;
  }
  if (doc.overflowed()) return Result::Error;
  if (!changed) return Result::Unchanged;

  struct Writer {
    HalFile& file;
    bool ok = true;
    size_t write(uint8_t byte) { return write(&byte, 1); }
    size_t write(const uint8_t* bytes, size_t size) {
      if (ok && file.write(bytes, size) != size) ok = false;
      return ok ? size : 0;
    }
  };
  file = Storage.open(stage, O_WRONLY | O_CREAT | O_EXCL);
  if (!file) return Result::Error;
  Writer writer{file};
  const auto written = serializeJson(doc, writer);
  const bool synced = writer.ok && written && file.sync();
  return file.close() && synced ? Result::Staged : Result::Error;
}
