#include "ProtectedBookMove.h"

#include <ArduinoJson.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_random.h>
#include <nvs.h>
#include <strings.h>

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>

#include "CrossPointState.h"
#include "ProtectedFileReplacement.h"
#include "ProtectedPaths.h"
#include "RecentBooksStore.h"
#include "util/BookCacheDerived.h"
#include "util/BookmarkUtil.h"
#include "util/StoragePathUtils.h"
#include "util/TaskWatchdog.h"

namespace {
constexpr char ROOT[] = "/.crosspoint/.transfer";
constexpr char NAMESPACE[] = "xpmove";
constexpr char KEY[] = "record";
constexpr uint32_t MAGIC = 0x31564d58;
constexpr size_t MAX_PATH = 512;
constexpr size_t BUFFER_SIZE = 2048;

struct Record {
  uint32_t magic = MAGIC;
  uint32_t nonce[4]{};
  char source[MAX_PATH]{};
  char destination[MAX_PATH]{};
  uint32_t checksum = 0;
};

uint32_t checksum(const Record& record) {
  uint32_t hash = 2166136261u;
  const auto* bytes = reinterpret_cast<const uint8_t*>(&record);
  for (size_t i = 0; i < offsetof(Record, checksum); ++i) hash = (hash ^ bytes[i]) * 16777619u;
  return hash;
}

enum class RecordStatus { Missing, Valid, Error };
RecordStatus readRecord(Record& record) {
  nvs_handle_t handle;
  esp_err_t error = nvs_open(NAMESPACE, NVS_READONLY, &handle);
  if (error == ESP_ERR_NVS_NOT_FOUND) return RecordStatus::Missing;
  if (error != ESP_OK) return RecordStatus::Error;
  size_t size = sizeof(record);
  error = nvs_get_blob(handle, KEY, &record, &size);
  nvs_close(handle);
  if (error == ESP_ERR_NVS_NOT_FOUND) return RecordStatus::Missing;
  if (error != ESP_OK || size != sizeof(record) || record.magic != MAGIC || record.checksum != checksum(record) ||
      !memchr(record.source, '\0', sizeof(record.source)) ||
      !memchr(record.destination, '\0', sizeof(record.destination)) || record.source[0] != '/' ||
      record.destination[0] != '/' || protectedpaths::isSensitivePath(record.source) ||
      protectedpaths::isSensitivePath(record.destination))
    return RecordStatus::Error;
  return RecordStatus::Valid;
}

bool writeRecord(Record& record) {
  record.checksum = checksum(record);
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
  const bool ok = nvs_set_blob(handle, KEY, &record, sizeof(record)) == ESP_OK && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}

bool clearRecord() {
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
  const esp_err_t erased = nvs_erase_key(handle, KEY);
  const bool ok = (erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}

std::string directoryFor(const Record& record) {
  char directory[64];
  snprintf(directory, sizeof(directory), "%s/%08X%08X%08X%08X", ROOT, static_cast<unsigned>(record.nonce[0]),
           static_cast<unsigned>(record.nonce[1]), static_cast<unsigned>(record.nonce[2]),
           static_cast<unsigned>(record.nonce[3]));
  return directory;
}

// Treat an absent parent as absence, but never conflate a read error with it.
bool definitelyAbsent(std::string path) {
  while (path.size() > 1) {
    if (isPathDefinitelyAbsent(path)) return true;
    const auto slash = path.find_last_of('/');
    if (slash == std::string::npos || slash == 0) return false;
    path.resize(slash);
  }
  return false;
}

bool regularFile(const std::string& path, bool& exists) {
  HalFile file = Storage.open(path.c_str());
  if (!file) {
    exists = false;
    return definitelyAbsent(path);
  }
  exists = true;
  const bool ok = !file.isDirectory();
  return file.close() && ok;
}

// Destination must be absent and remain so until O_EXCL creates it. Verify
// the complete result byte-for-byte while the source remains untouched.
bool copyVerified(const std::string& source, const std::string& destination, bool* created = nullptr) {
  if (created) *created = false;
  HalFile input = Storage.open(source.c_str());
  if (!input || input.isDirectory()) return false;
  const uint64_t size = input.fileSize64();
  auto buffer = makeUniqueNoThrow<uint8_t[]>(BUFFER_SIZE * 2);
  if (!buffer) return false;
  HalFile output = Storage.open(destination.c_str(), O_WRONLY | O_CREAT | O_EXCL);
  if (!output) return false;
  if (created) *created = true;
  TaskWatchdogYield watchdog;
  uint64_t remaining = size;
  bool ok = true;
  while (remaining) {
    watchdog.tick();
    const size_t want = static_cast<size_t>(remaining < BUFFER_SIZE ? remaining : BUFFER_SIZE);
    const int count = input.read(buffer.get(), want);
    if (count <= 0 || static_cast<size_t>(count) > want ||
        output.write(buffer.get(), count) != static_cast<size_t>(count)) {
      ok = false;
      break;
    }
    remaining -= count;
  }
  if (!output.close()) ok = false;
  if (!input.close()) ok = false;
  if (!ok || remaining) return false;
  input = Storage.open(source.c_str());
  output = Storage.open(destination.c_str());
  if (!input || !output || input.fileSize64() != size || output.fileSize64() != size) return false;
  remaining = size;
  while (remaining) {
    watchdog.tick();
    const size_t want = static_cast<size_t>(remaining < BUFFER_SIZE ? remaining : BUFFER_SIZE);
    const int a = input.read(buffer.get(), want);
    const int b = output.read(buffer.get() + BUFFER_SIZE, want);
    if (a <= 0 || a != b || static_cast<size_t>(a) > want || memcmp(buffer.get(), buffer.get() + BUFFER_SIZE, a)) {
      ok = false;
      break;
    }
    remaining -= a;
  }
  if (!input.close()) ok = false;
  if (!output.close()) ok = false;
  return ok && !remaining;
}

std::string cachePath(const std::string& book) {
  const char* prefix = FsHelpers::hasReflowableBookExtension(book) ? "epub_"
                       : FsHelpers::hasXtcExtension(book)          ? "xtc_"
                                                                   : nullptr;
  return prefix ? std::string("/.crosspoint/") + prefix + std::to_string(std::hash<std::string>{}(book)) : "";
}

struct Pair {
  std::string source, destination;
  bool exists = false;
  bool attempted = false;
  bool created = false;
};
constexpr size_t MAX_PAIRS = 16;
struct Pairs {
  std::array<Pair, MAX_PAIRS> items;
  size_t count = 0;
  bool add(const std::string& from, const std::string& to) {
    if (count == items.size()) return false;
    items[count++] = {from, to, false};
    return true;
  }
};

enum class Reference { Other, Same, Unknown };
Reference referenceTo(const std::string& source, HalFile& sourceFile, const std::string& path) {
  if (path.empty()) return Reference::Other;
  if (path == source) return Reference::Same;
  HalFile file = Storage.open(path.c_str());
  if (!file) return definitelyAbsent(path) ? Reference::Other : Reference::Unknown;
  if (file.isDirectory()) return file.close() ? Reference::Other : Reference::Unknown;
  const uint64_t sourceSize = sourceFile.fileSize64();
  const uint64_t otherSize = file.fileSize64();
  const auto sourceCluster = sourceFile.firstCluster();
  const auto otherCluster = file.firstCluster();
  if (!file.close()) return Reference::Unknown;
  if (sourceCluster >= 2 && otherCluster >= 2)
    return sourceCluster == otherCluster ? Reference::Same : Reference::Other;
  if ((!sourceSize && otherSize && otherCluster >= 2) || (!otherSize && sourceSize && sourceCluster >= 2))
    return Reference::Other;
  return Reference::Unknown;
}

bool collectPairs(const std::string& source, const std::string& destination, Pairs& pairs, std::string& sourceCache,
                  std::string& destinationCache) {
  sourceCache = cachePath(source);
  destinationCache = cachePath(destination);
  if ((!sourceCache.empty()) != (!destinationCache.empty())) return false;
  if (!sourceCache.empty()) {
    const bool fromXtc = FsHelpers::hasXtcExtension(source);
    if (fromXtc != FsHelpers::hasXtcExtension(destination)) return false;
    for (const char* suffix : {"/progress.bin", "/progress.bin.tmp", "/links.bin"})
      if (!pairs.add(sourceCache + suffix, destinationCache + suffix)) return false;
    const auto oldBookmark = BookmarkUtil::getBookmarkPath(source);
    const auto newBookmark = BookmarkUtil::getBookmarkPath(destination);
    for (const char* suffix : {"", ".tmp", ".bak"})
      if (!pairs.add(oldBookmark + suffix, newBookmark + suffix)) return false;
    const auto oldClipping =
        std::string("/.crosspoint/clippings/epub_") + std::to_string(std::hash<std::string>{}(source)) + ".bin";
    const auto newClipping =
        std::string("/.crosspoint/clippings/epub_") + std::to_string(std::hash<std::string>{}(destination)) + ".bin";
    for (const char* suffix : {"", ".bak", ".tmp", ".deleted", ".migrate.bak"})
      if (!pairs.add(oldClipping + suffix, newClipping + suffix)) return false;
  }
  for (const char* suffix : {".key", ".key.tmp", ".rights", ".rights.tmp"})
    if (!pairs.add(source + suffix, destination + suffix)) return false;
  return pairs.add(source, destination);
}

struct GeneratedDir {
  bool sections;
};
bool checkGenerated(const char* name, bool directory, void* context) {
  if (directory) return false;
  const auto& generated = *static_cast<GeneratedDir*>(context);
  const char* suffix = name;
  if (!generated.sections && !strncasecmp(suffix, ".tmp_", 5)) suffix += 5;
  if (!book_cache_derived::digits(suffix)) return false;
  return generated.sections ? (!strcasecmp(suffix, ".bin") || !strcasecmp(suffix, ".bin.part"))
                            : !strcasecmp(suffix, ".html");
}

struct CacheWalk {
  std::string source;
  std::string destination;
  size_t depth;
  bool copy;
};
bool visitCache(const char* name, bool directory, void* context) {
  auto& walk = *static_cast<CacheWalk*>(context);
  const std::string source = walk.source + "/" + name;
  const std::string destination = walk.destination + "/" + name;
  if (walk.depth == 0) {
    const auto kind = book_cache_derived::classify(name, directory);
    if (kind == book_cache_derived::Kind::File) {
      // Recent-book entries can point at a size-specific thumbnail or cover.
      // The book bytes have not changed, so these images remain reusable.
      const bool cover = !strncasecmp(name, "cover", 5) || !strncasecmp(name, "thumb_", 6);
      return !cover || !walk.copy || copyVerified(source, destination);
    }
    if (kind == book_cache_derived::Kind::Directory) {
      GeneratedDir generated{!strcasecmp(name, "sections")};
      return Storage.visitDirectoryChecked(source.c_str(), checkGenerated, &generated);
    }
    if (!directory &&
        (!strcasecmp(name, "progress.bin") || !strcasecmp(name, "progress.bin.tmp") || !strcasecmp(name, "links.bin")))
      return true;
  }
  if (!directory) return !walk.copy || copyVerified(source, destination);
  // The HAL exposes a finite number of handles; reject unusually deep user
  // trees before the journal is written rather than leave a partial copy.
  if (walk.depth >= 3) return false;
  if (walk.copy && !Storage.mkdir(destination.c_str(), false)) return false;
  CacheWalk child{source, destination, walk.depth + 1, walk.copy};
  return Storage.visitDirectoryChecked(source.c_str(), visitCache, &child);
}

// Only call for a directory that this uninterrupted operation created from a
// checked-absent path while holding ExclusiveStorage. No source data is touched.
bool removeOwnedTree(std::string path);
bool removeOwnedChild(const char* name, bool directory, void* context) {
  const std::string path = *static_cast<const std::string*>(context) + "/" + name;
  if (directory) return removeOwnedTree(path);
  Storage.remove(path.c_str());
  return definitelyAbsent(path);
}
bool removeOwnedTree(std::string path) {
  if (!Storage.visitDirectoryChecked(path.c_str(), removeOwnedChild, &path)) return false;
  Storage.rmdir(path.c_str());
  return definitelyAbsent(path);
}

bool writeInfo(const Record& record, const std::string& directory) {
  const std::string path = directory + "/INFO.TXT";
  const std::string info = std::string("CrossPoint interrupted book move\nSource: ") + record.source +
                           "\nDestination: " + record.destination +
                           "\nSTATE.BAK: previous /.crosspoint/state.json when present.\n"
                           "RECENT.BAK: previous /.crosspoint/recent.json when present.\n"
                           "Copy all files to a safe place before making changes. Backups may be incomplete.\n"
                           "Check current files and backups are valid JSON and match the book you retain.\n"
                           "Restore a verified backup only if the corresponding current file needs it.\n"
                           "Reset recovery does not restore state.json or recent.json.\n";
  HalFile file = Storage.open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL);
  if (!file) return false;
  const bool wrote = file.write(reinterpret_cast<const uint8_t*>(info.data()), info.size()) == info.size();
  if (!file.close() || !wrote) return false;
  file = Storage.open(path.c_str());
  if (!file || file.fileSize64() != info.size()) return false;
  for (size_t i = 0; i < info.size(); ++i)
    if (file.read() != static_cast<uint8_t>(info[i])) return false;
  return file.close();
}

bool verifyJson(const std::string& path, const JsonDocument& doc) {
  if (doc.overflowed()) return false;
  const size_t needed = measureJson(doc);
  String expected;
  if (serializeJson(doc, expected) != needed || expected.length() != needed) return false;
  HalFile file = Storage.open(path.c_str());
  if (!file || file.fileSize64() != expected.length()) return false;
  for (size_t i = 0; i < expected.length(); ++i)
    if (file.read() != static_cast<uint8_t>(expected[i])) return false;
  return file.close();
}
}  // namespace

bool protectedbookmove::hasPending() {
  Record record{};
  return readRecord(record) != RecordStatus::Missing;
}

bool protectedbookmove::pendingInfo(std::string& destination, std::string& recoveryDirectory) {
  Record record{};
  if (readRecord(record) != RecordStatus::Valid) return false;
  destination = record.destination;
  recoveryDirectory = directoryFor(record);
  return true;
}

bool protectedbookmove::discardPendingRecord() {
  HalStorage::ExclusiveStorage storage;
  Record record{};
  if (readRecord(record) == RecordStatus::Missing) return true;
  return clearRecord() && readRecord(record) == RecordStatus::Missing;
}

protectedbookmove::Result protectedbookmove::move(const std::string& source, const std::string& destination) {
  HalStorage::ExclusiveStorage storage;
  if (source.empty() || destination.empty() || source.size() >= MAX_PATH || destination.size() >= MAX_PATH ||
      source.front() != '/' || destination.front() != '/' || source == destination ||
      protectedpaths::isBookProtectionSidecar(source.c_str()) ||
      protectedpaths::isBookProtectionSidecar(destination.c_str()) || protectedpaths::isSensitivePath(source.c_str()) ||
      protectedpaths::isSensitivePath(destination.c_str()) || !Storage.hasExactPathSpelling(source, false) ||
      !Storage.hasExactPathSpelling(destination, true) || !definitelyAbsent(destination))
    return Result::NotStarted;
  Record record{};
  if (readRecord(record) != RecordStatus::Missing || ProtectedFileReplacement::hasPending())
    return Result::RecoveryRequired;
  auto pairs = makeUniqueNoThrow<Pairs>();
  if (!pairs) return Result::NotStarted;
  std::string oldCache, newCache;
  if (!collectPairs(source, destination, *pairs, oldCache, newCache)) return Result::NotStarted;
  if (!newCache.empty() && oldCache != newCache && !definitelyAbsent(newCache)) return Result::NotStarted;
  bool sourceCacheExists = false;
  if (!oldCache.empty() && oldCache != newCache) {
    HalFile cache = Storage.open(oldCache.c_str());
    if (cache) {
      sourceCacheExists = true;
      if (!cache.isDirectory() || !cache.close()) return Result::NotStarted;
      CacheWalk walk{oldCache, newCache, 0, false};
      if (!Storage.visitDirectoryChecked(oldCache.c_str(), visitCache, &walk)) return Result::NotStarted;
    } else if (!definitelyAbsent(oldCache)) {
      return Result::NotStarted;
    }
  }
  for (size_t i = 0; i < pairs->count; ++i) {
    auto& pair = pairs->items[i];
    if (!regularFile(pair.source, pair.exists)) return Result::NotStarted;
    if (pair.source != pair.destination && !definitelyAbsent(pair.destination)) return Result::NotStarted;
  }
  if (!pairs->items[pairs->count - 1].exists) return Result::NotStarted;
  HalFile sourceFile = Storage.open(source.c_str());
  if (!sourceFile) return Result::NotStarted;
  const auto openReference = referenceTo(source, sourceFile, APP_STATE.openEpubPath);
  if (openReference == Reference::Unknown || (openReference == Reference::Same && APP_STATE.openEpubPath != source))
    return Result::NotStarted;
  std::array<std::string, RecentBooksStore::MAX_RECENT_BOOKS> recentReferences;
  size_t recentCount = 0;
  for (const auto& recent : RECENT_BOOKS.getBooks()) {
    const auto reference = referenceTo(source, sourceFile, recent.path);
    if (reference == Reference::Unknown) return Result::NotStarted;
    if (reference == Reference::Same) {
      if (recent.path != source) return Result::NotStarted;
      if (!oldCache.empty() && recent.coverBmpPath.rfind(oldCache, 0) == 0 &&
          (recent.coverBmpPath.size() == oldCache.size() || recent.coverBmpPath[oldCache.size()] != '/' ||
           recent.coverBmpPath.find('/', oldCache.size() + 1) != std::string::npos))
        return Result::NotStarted;
      if (recentCount == recentReferences.size()) return Result::NotStarted;
      recentReferences[recentCount++] = recent.path;
    }
  }
  if (!sourceFile.close()) return Result::NotStarted;
  for (const char* path : {"/.crosspoint/state.json.tmp", "/.crosspoint/recent.json.tmp"})
    if (!definitelyAbsent(path)) return Result::NotStarted;

  // Reuse the checked record rather than holding two path-sized records on the
  // loop task's stack.
  record.magic = MAGIC;
  memset(record.nonce, 0, sizeof(record.nonce));
  memset(record.source, 0, sizeof(record.source));
  memset(record.destination, 0, sizeof(record.destination));
  record.checksum = 0;
  memcpy(record.source, source.c_str(), source.size());
  memcpy(record.destination, destination.c_str(), destination.size());
  for (auto& part : record.nonce) part = esp_random();
  if (!Storage.exists(ROOT) && !Storage.mkdir(ROOT, true) && !Storage.exists(ROOT)) return Result::NotStarted;
  if (!writeRecord(record)) return Result::RecoveryRequired;
  const std::string directory = directoryFor(record);
  bool privateDirectoryCreated = false;
  bool destinationCacheCreated = false;
  const auto rollback = [&]() {
    // This path is used only before changing recent/state JSON. All target
    // files were exclusively created while we still hold the storage lock.
    if (destinationCacheCreated && !removeOwnedTree(newCache)) return Result::RecoveryRequired;
    for (size_t i = 0; i < pairs->count; ++i) {
      const auto& pair = pairs->items[i];
      if (!pair.attempted) continue;
      if (pair.created) Storage.remove(pair.destination.c_str());
      if (!definitelyAbsent(pair.destination)) return Result::RecoveryRequired;
    }
    if (!clearRecord() || readRecord(record) != RecordStatus::Missing) return Result::RecoveryRequired;
    if (privateDirectoryCreated) {
      Storage.remove((directory + "/STATE.BAK").c_str());
      Storage.remove((directory + "/RECENT.BAK").c_str());
      Storage.remove((directory + "/INFO.TXT").c_str());
      Storage.rmdir(directory.c_str());
    }
    return Result::NotStarted;
  };
  if (!Storage.mkdir(directory.c_str(), false)) return rollback();
  privateDirectoryCreated = true;
  if (!writeInfo(record, directory)) return rollback();
  for (const auto& item : {std::pair<const char*, const char*>{"/.crosspoint/state.json", "/STATE.BAK"},
                           {"/.crosspoint/recent.json", "/RECENT.BAK"}}) {
    bool exists = false;
    if (!regularFile(item.first, exists) || (exists && !copyVerified(item.first, directory + item.second)))
      return rollback();
  }
  if (!newCache.empty() && oldCache != newCache) {
    if (!Storage.mkdir(newCache.c_str(), false))
      return definitelyAbsent(newCache) ? rollback() : Result::RecoveryRequired;
    destinationCacheCreated = true;
  }
  if (sourceCacheExists) {
    CacheWalk walk{oldCache, newCache, 0, true};
    if (!Storage.visitDirectoryChecked(oldCache.c_str(), visitCache, &walk)) return rollback();
  }
  for (size_t i = 0; i < pairs->count; ++i) {
    auto& pair = pairs->items[i];
    if (!pair.exists || pair.source == pair.destination) continue;
    pair.attempted = true;
    if (!copyVerified(pair.source, pair.destination, &pair.created)) return rollback();
  }
  if (recentCount) {
    for (size_t i = 0; i < recentCount; ++i)
      if (!RECENT_BOOKS.updatePath(recentReferences[i], destination, oldCache, newCache))
        return Result::RecoveryRequired;
    JsonDocument doc;
    RECENT_BOOKS.toJson(doc);
    if (!verifyJson(RECENT_BOOKS.getFilePath(), doc)) return Result::RecoveryRequired;
  }
  if (openReference == Reference::Same) {
    APP_STATE.openEpubPath = destination;
    if (!APP_STATE.saveToFile()) return Result::RecoveryRequired;
    JsonDocument doc;
    APP_STATE.toJson(doc);
    if (!verifyJson(APP_STATE.getFilePath(), doc)) return Result::RecoveryRequired;
  }
  if ((library::isLibraryBookFile(source.c_str()) || library::isLibraryBookFile(destination.c_str())) &&
      !library::markLibraryIndexDirty())
    return Result::RecoveryRequired;
  if (!Storage.remove(source.c_str()) && !definitelyAbsent(source)) return Result::RecoveryRequired;
  if (!clearRecord()) return Result::RecoveryRequired;
  Storage.remove((directory + "/STATE.BAK").c_str());
  Storage.remove((directory + "/RECENT.BAK").c_str());
  Storage.remove((directory + "/INFO.TXT").c_str());
  Storage.rmdir(directory.c_str());
  return Result::Moved;
}
