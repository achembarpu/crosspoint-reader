#include "BookMoveJournal.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_random.h>
#include <nvs.h>
#include <wolfssl/wolfcrypt/sha256.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string_view>

#include "CrossPointState.h"
#include "LcpInstallJournal.h"
#include "ProtectedFileReplacement.h"
#include "ProtectedPaths.h"
#include "RecentBooksStore.h"
#include "util/BookStateGuard.h"
#include "util/BookmarkSlots.h"
#include "util/BookmarkUtil.h"
#include "util/StoragePathUtils.h"
#include "util/TaskWatchdog.h"

namespace {
constexpr char ROOT[] = "/.crosspoint/.transfer";
constexpr char NVS_NAMESPACE[] = "xpbkmove";
constexpr char NVS_KEY[] = "record";
constexpr uint32_t MAGIC = 0x31564d42;  // BMV1
constexpr size_t MAX_PATH = 512;
constexpr size_t MAX_DIRECTORY_DEPTH = 10;
constexpr size_t BLOCK_SIZE = 2048;
constexpr const char* CACHE_PREFIXES[] = {"epub_", "xtc_", "txt_"};
constexpr const char* BOOK_SIDECARS[] = {".key", ".rights", ".meta.json"};
constexpr const char* CLIPPING_SUFFIXES[] = {"", ".bak", ".tmp", ".deleted", ".migrate.bak"};

enum class Phase : uint32_t { Copying = 1, Committed = 2 };
enum class RecordStatus { Missing, Valid, Error };
enum class Presence { Absent, File, Directory, Error };
enum class Kind : uint8_t { File = 1, Directory, State, Recents, BookmarkOwner };

struct Digest {
  uint64_t size = 0;
  uint8_t hash[32]{};
  bool operator==(const Digest& other) const { return size == other.size && !memcmp(hash, other.hash, sizeof(hash)); }
};

struct Record {
  uint32_t magic = MAGIC;
  Phase phase = Phase::Copying;
  uint32_t nonce[4]{};
  char source[MAX_PATH]{};
  char destination[MAX_PATH]{};
  Digest plan{};
  uint32_t checksum = 0;
};

struct Entry {
  Digest digest{};
  Digest previous{};  // Only used for a global reference file.
  uint16_t sourceLength = 0;
  uint16_t destinationLength = 0;
  Kind kind = Kind::File;
  uint32_t index = 0;
  uint32_t checksum = 0;
};

struct Item {
  Entry entry{};
  char source[MAX_PATH]{};
  char destination[MAX_PATH]{};
};

struct Work {
  Record record{};
  uint32_t nextIndex = 0;
  Item item{};
  // One half is reused for streaming copies, both halves compare a partial copy with its source.
  uint8_t buffer[2 * BLOCK_SIZE];
  wc_Sha256 sha{};
  TaskWatchdogYield watchdog;
};

std::string privateDirectory(const Record& record) {
  char path[64];
  snprintf(path, sizeof(path), "%s/M%08X%08X%08X%08X", ROOT, static_cast<unsigned>(record.nonce[0]),
           static_cast<unsigned>(record.nonce[1]), static_cast<unsigned>(record.nonce[2]),
           static_cast<unsigned>(record.nonce[3]));
  return path;
}

uint32_t updateChecksum(uint32_t hash, const void* value, size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(value);
  for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 16777619u;
  return hash;
}

uint32_t recordChecksum(const Record& record) {
  return updateChecksum(2166136261u, &record, offsetof(Record, checksum));
}

uint32_t entryChecksum(const Entry& entry, const char* source, const char* destination) {
  auto hash = updateChecksum(2166136261u, &entry, offsetof(Entry, checksum));
  hash = updateChecksum(hash, source, entry.sourceLength);
  return updateChecksum(hash, destination, entry.destinationLength);
}

#if defined(SIMULATOR)
void simulatePowerCut(const char* point) {
  const char* cut = std::getenv("CROSSPOINT_SIM_BOOK_MOVE_CUT");
  if (cut && !strcmp(cut, point)) std::_Exit(86);
}
#endif

RecordStatus readRecord(Record& record) {
  nvs_handle_t handle;
  esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
  if (error == ESP_ERR_NVS_NOT_FOUND) return RecordStatus::Missing;
  if (error != ESP_OK) return RecordStatus::Error;
  size_t size = sizeof(record);
  error = nvs_get_blob(handle, NVS_KEY, &record, &size);
  nvs_close(handle);
  if (error == ESP_ERR_NVS_NOT_FOUND) return RecordStatus::Missing;
  if (error != ESP_OK || size != sizeof(record) || record.magic != MAGIC || record.checksum != recordChecksum(record) ||
      (record.phase != Phase::Copying && record.phase != Phase::Committed) ||
      !memchr(record.source, '\0', sizeof(record.source)) ||
      !memchr(record.destination, '\0', sizeof(record.destination)) ||
      !protectedpaths::isPluginWritePath(record.source) || !protectedpaths::isPluginWritePath(record.destination))
    return RecordStatus::Error;
  return RecordStatus::Valid;
}

bool saveRecord(Record& record) {
  record.checksum = recordChecksum(record);
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
  const bool ok = nvs_set_blob(handle, NVS_KEY, &record, sizeof(record)) == ESP_OK && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}

bool clearRecord() {
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
  const auto erased = nvs_erase_key(handle, NVS_KEY);
  const bool ok = (erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}

Presence presence(const std::string& path) {
  HalFile file = Storage.open(path.c_str());
  if (file) {
    const bool directory = file.isDirectory();
    if (!file.close() || !Storage.hasExactPathSpelling(path, false)) return Presence::Error;
    return directory ? Presence::Directory : Presence::File;
  }
  // A checked scan cannot open an absent intermediate directory.
  for (std::string parent = path; parent.size() > 1;) {
    if (isPathDefinitelyAbsent(parent)) return Presence::Absent;
    const auto slash = parent.rfind('/');
    if (!slash || slash == std::string::npos) break;
    parent.resize(slash);
  }
  return Presence::Error;
}

struct Receipt {
  uint32_t index;
  uint32_t entryChecksum;
  uint32_t firstCluster;
  uint32_t checksum;
};

bool saveReceipt(HalFile& receipts, HalFile& destination, const Entry& entry) {
  const bool directory = entry.kind == Kind::Directory;
  if (!directory && !destination.sync()) return false;
  Receipt receipt{entry.index, entry.checksum, destination.firstCluster(), 0};
  receipt.checksum = updateChecksum(2166136261u, &receipt, offsetof(Receipt, checksum));
  return receipts.seek64(static_cast<uint64_t>(entry.index) * sizeof(Receipt)) &&
         receipts.write(reinterpret_cast<const uint8_t*>(&receipt), sizeof(receipt)) == sizeof(receipt) &&
         receipts.sync();
}

bool hasReceipt(HalFile& receipts, const Item& item) {
  Receipt receipt{};
  if (!receipts || !receipts.seek64(static_cast<uint64_t>(item.entry.index) * sizeof(Receipt)) ||
      receipts.read(&receipt, sizeof(receipt)) != sizeof(receipt) || receipt.index != item.entry.index ||
      receipt.entryChecksum != item.entry.checksum ||
      receipt.checksum != updateChecksum(2166136261u, &receipt, offsetof(Receipt, checksum)))
    return false;
  HalFile file = Storage.open(item.destination);
  if (!file) return false;
  const auto cluster = file.firstCluster();
  const bool closed = file.close();
#if defined(SIMULATOR)
  if (item.entry.kind == Kind::Directory) return closed;
#endif
  // Empty FAT files have no identifying chain. Preserve an ambiguous one for manual recovery.
  return closed && cluster >= 2 && cluster == receipt.firstCluster;
}

bool digestFile(const char* path, Digest& digest, Work& work, HalFile* copy = nullptr, HalFile* receipts = nullptr) {
  HalFile input = Storage.open(path);
  if (!input || input.isDirectory() || wc_InitSha256(&work.sha) != 0) return false;
  digest.size = input.fileSize64();
  uint64_t remaining = digest.size;
  bool ok = true;
  while (remaining) {
    work.watchdog.tick();
    const size_t count = static_cast<size_t>(std::min<uint64_t>(remaining, BLOCK_SIZE));
    const int n = input.read(work.buffer, count);
    if (n <= 0 || static_cast<size_t>(n) > count || wc_Sha256Update(&work.sha, work.buffer, n) != 0 ||
        (copy && copy->write(work.buffer, n) != static_cast<size_t>(n))) {
      ok = false;
      break;
    }
    if (receipts && remaining == digest.size) {
      if (!saveReceipt(*receipts, *copy, work.item.entry)) {
        ok = false;
        break;
      }
#if defined(SIMULATOR)
      if (!strcmp(path, work.record.source)) simulatePowerCut("copy-book");
#endif
    }
    remaining -= n;
  }
  ok = ok && wc_Sha256Final(&work.sha, digest.hash) == 0;
  wc_Sha256Free(&work.sha);
  return input.close() && ok;
}

bool matches(const char* path, const Digest& expected, Work& work) {
  Digest actual{};
  return digestFile(path, actual, work) && actual == expected;
}

bool independent(HalFile& first, HalFile& second) {
  const uint32_t a = first.firstCluster();
  const uint32_t b = second.firstCluster();
  // Empty files legitimately have no allocated cluster.
  return (!first.fileSize64() || a >= 2) && (!second.fileSize64() || b >= 2) && (a < 2 || b < 2 || a != b);
}

// A partial exclusive copy can be undone only if its bytes are a prefix of the
// recorded source and it does not share its storage chain. Ambiguity gates boot.
bool independentPrefix(const char* full, const char* partial, Work& work) {
  HalFile first = Storage.open(full);
  HalFile second = Storage.open(partial);
  if (!first || !second || first.isDirectory() || second.isDirectory() || first.fileSize64() < second.fileSize64() ||
      !independent(first, second))
    return false;
  for (uint64_t remaining = second.fileSize64(); remaining;) {
    work.watchdog.tick();
    const size_t count = static_cast<size_t>(std::min<uint64_t>(remaining, BLOCK_SIZE));
    const int n = first.read(work.buffer, count);
    if (n <= 0 || static_cast<size_t>(n) > count || second.read(work.buffer + BLOCK_SIZE, n) != n ||
        memcmp(work.buffer, work.buffer + BLOCK_SIZE, n))
      return false;
    remaining -= n;
  }
  const bool firstClosed = first.close();
  return second.close() && firstClosed;
}

bool independentFiles(const char* source, const char* destination) {
  HalFile first = Storage.open(source);
  HalFile second = Storage.open(destination);
  const bool separate = first && second && !first.isDirectory() && !second.isDirectory() && independent(first, second);
  const bool closed = first.close();
  return second.close() && closed && separate;
}

bool independentDirectories(const char* source, const char* destination) {
  HalFile first = Storage.open(source);
  HalFile second = Storage.open(destination);
  if (!first || !second || !first.isDirectory() || !second.isDirectory()) return false;
#if defined(SIMULATOR)
  // POSIX does not allow hard links to directories; the HAL only exposes inode IDs for files.
  const bool separate = true;
#else
  const auto a = first.firstCluster();
  const auto b = second.firstCluster();
  const bool separate = a >= 2 && b >= 2 && a != b;
#endif
  const bool closed = first.close();
  return second.close() && closed && separate;
}

bool copyTo(const char* source, const std::string& destination, const Digest& expected, bool create, Work& work,
            HalFile* receipts = nullptr) {
  if (create && !receipts) {
    const auto slash = destination.rfind('/');
    const auto parent = slash == 0 ? "/" : destination.substr(0, slash);
    if (parent != "/" && !Storage.ensureDirectoryExists(parent.c_str())) return false;
  }
  const auto flags = create ? (O_WRONLY | O_CREAT | O_EXCL) : (O_WRONLY | O_TRUNC);
  HalFile output = Storage.open(destination.c_str(), flags);
  if (!output) return false;
#if defined(SIMULATOR)
  if (!create) simulatePowerCut("reference-write");
#endif
  Digest actual{};
  const bool copied = digestFile(source, actual, work, &output, receipts) && actual == expected;
  if (copied && receipts && !actual.size && !saveReceipt(*receipts, output, work.item.entry)) return false;
  const bool synced = copied && output.sync();
  return output.close() && synced && matches(destination.c_str(), expected, work);
}

bool addEntry(HalFile& plan, Kind kind, const std::string& source, const std::string& destination, Work& work,
              const Digest& previous = {}) {
  if (source.empty() || destination.empty() || source.size() >= MAX_PATH || destination.size() >= MAX_PATH)
    return false;
  Entry entry{};
  entry.kind = kind;
  if (kind == Kind::File || kind == Kind::Directory || kind == Kind::BookmarkOwner) {
    if (work.nextIndex == UINT32_MAX) return false;
    entry.index = work.nextIndex++;
  }
  entry.previous = previous;
  entry.sourceLength = source.size();
  entry.destinationLength = destination.size();
  if (kind != Kind::Directory && !digestFile(source.c_str(), entry.digest, work)) return false;
  entry.checksum = entryChecksum(entry, source.data(), destination.data());
  const uint16_t recordSize = sizeof(entry) + source.size() + destination.size() + sizeof(uint16_t);
  return plan.write(reinterpret_cast<const uint8_t*>(&entry), sizeof(entry)) == sizeof(entry) &&
         plan.write(reinterpret_cast<const uint8_t*>(source.data()), source.size()) == source.size() &&
         plan.write(reinterpret_cast<const uint8_t*>(destination.data()), destination.size()) == destination.size() &&
         plan.write(reinterpret_cast<const uint8_t*>(&recordSize), sizeof(recordSize)) == sizeof(recordSize);
}

bool addOptional(HalFile& plan, const std::string& source, const std::string& destination, Work& work) {
  if (presence(destination) != Presence::Absent) return false;
  switch (presence(source)) {
    case Presence::Absent:
      return true;
    case Presence::File:
      return addEntry(plan, Kind::File, source, destination, work);
    default:
      return false;
  }
}

bool addTree(HalFile& plan, const std::string& source, const std::string& destination, size_t depth, Work& work) {
  if (depth == MAX_DIRECTORY_DEPTH || source.size() >= MAX_PATH || destination.size() >= MAX_PATH) return false;
  struct Scan {
    HalFile& plan;
    const std::string& source;
    const std::string& destination;
    size_t depth;
    Work& work;
  } scan{plan, source, destination, depth, work};
  const auto entry = [](const char* name, bool directory, void* context) {
    auto& scan = *static_cast<Scan*>(context);
    if (!FsHelpers::isSafePathComponent(std::string_view(name))) return false;
    const std::string from = scan.source + "/" + name;
    const std::string to = scan.destination + "/" + name;
    return directory ? addTree(scan.plan, from, to, scan.depth + 1, scan.work)
                     : addEntry(scan.plan, Kind::File, from, to, scan.work);
  };
  return addEntry(plan, Kind::Directory, source, destination, work) &&
         Storage.visitDirectoryChecked(source.c_str(), entry, &scan);
}

std::string cacheRoot(const char* prefix, size_t hash) {
  return std::string("/.crosspoint/") + prefix + std::to_string(hash);
}

bool hasUniqueLegacyPaths(const std::string& directory, const std::string& source, size_t from, size_t to,
                          const std::string& oldBookmark, const std::string& newBookmark, size_t depth) {
  if (depth == MAX_DIRECTORY_DEPTH || directory.size() >= MAX_PATH) return false;
  struct Scan {
    const std::string& directory;
    const std::string& source;
    size_t from, to;
    const std::string& oldBookmark;
    const std::string& newBookmark;
    size_t depth;
  } scan{directory, source, from, to, oldBookmark, newBookmark, depth};
  return Storage.visitDirectoryChecked(
      directory.c_str(),
      [](const char* name, bool directory, void* context) {
        auto& scan = *static_cast<Scan*>(context);
        const auto path = (scan.directory == "/" ? "/" : scan.directory + "/") + name;
        if (directory) {
          if (scan.directory == "/" && !strcasecmp(name, ".crosspoint")) return true;
          return hasUniqueLegacyPaths(path, scan.source, scan.from, scan.to, scan.oldBookmark, scan.newBookmark,
                                      scan.depth + 1);
        }
        if (path == scan.source || !bookmove::isBook(name)) return true;
        const auto hash = std::hash<std::string>{}(path);
        if (hash == scan.from || hash == scan.to) return false;
        if (!FsHelpers::hasXtcExtension(name)) {
          const std::string bookmark = BookmarkUtil::getBookmarkPath(path);
          for (const auto* candidate : {&scan.oldBookmark, &scan.newBookmark}) {
            bool same = false;
            if (!Storage.compareFatPaths(*candidate, bookmark.c_str(), same) || same) return false;
          }
        }
        return true;
      },
      &scan);
}

const char* referenceName(Kind kind) { return kind == Kind::State ? "STATE" : "RECENT"; }

bool stageBookmarkOwner(HalFile& plan, const std::string& directory, const std::string& source,
                        const std::string& destination, const std::string& oldBookmark,
                        const std::string& newBookmark, Work& work) {
  const auto owner = oldBookmark + ".owner";
  const auto ownerPresence = presence(owner);
  if (ownerPresence == Presence::Absent) {
    // Orphan snapshots have no proven owner; leave them and refuse the move.
    return presence(oldBookmark + ".0") == Presence::Absent && presence(oldBookmark + ".1") == Presence::Absent;
  }
  if (ownerPresence != Presence::File || presence(newBookmark + ".owner") != Presence::Absent) return false;
  HalFile slot;
  size_t size = 0;
  const auto status = bookmarkSlots::open(oldBookmark, source, slot, size, false);
  if (status == bookmarkSlots::ReadResult::LoadedWithWarning) { slot.close(); return false; }
  if (status == bookmarkSlots::ReadResult::Unavailable ||
      ((status == bookmarkSlots::ReadResult::Loaded || status == bookmarkSlots::ReadResult::Recovered) &&
       !slot.close())) return false;
  const auto staged = directory + "/BMARK.NEW";
  Digest previous{};
  return digestFile(owner.c_str(), previous, work) &&
         bookmarkSlots::stageReboundOwner(owner, source, destination, staged) &&
         addEntry(plan, Kind::BookmarkOwner, staged, newBookmark + ".owner", work, previous);
}

bool stageReference(HalFile& plan, Kind kind, const std::string& directory, const std::string& oldCache,
                    const std::string& newCache, Work& work) {
  const bool recent = kind == Kind::Recents;
  const char* original = recent ? RecentBooksStore::getFilePath() : CrossPointState::getFilePath();
  const std::string stage = directory + "/" + referenceName(kind) + ".NEW";
  const auto status = stageBookReferences(original, recent, work.record.source, work.record.destination, oldCache,
                                          newCache, stage.c_str());
  if (status == ReferenceRewrite::Unchanged) return true;
  if (status == ReferenceRewrite::Error) return false;
  Digest previous{};
  const auto backup = directory + "/" + referenceName(kind) + ".OLD";
  return digestFile(original, previous, work) && copyTo(original, backup, previous, true, work) &&
         addEntry(plan, kind, stage, original, work, previous);
}

// A CSS receipt is bound to the original cache path and allocation identity.
// Copying it to a new cache root would make recovery unprovable.
bool noCssPublicationArtifacts(const std::string& root) {
  const auto status = presence(root);
  if (status == Presence::Absent) return true;
  if (status != Presence::Directory) return false;
  return Storage.visitDirectoryChecked(root.c_str(), [](const char* name, bool, void*) {
    for (const char* artifact : {"css_rules.cache.tmp", "css_rules.cache.bak", "css_rules.cache.intent",
                                 "css_rules.cache.stage", "css_rules.cache.previous"})
      if (!strcasecmp(name, artifact)) return false;
    return true;
  }, nullptr);
}

bool buildPlan(const std::string& source, const std::string& destination, const std::string& directory,
               const std::string& planPath, Work& work) {
  const auto from = std::hash<std::string>{}(source);
  const auto to = std::hash<std::string>{}(destination);
  const auto oldBookmark = BookmarkUtil::getBookmarkPath(source);
  const auto newBookmark = BookmarkUtil::getBookmarkPath(destination);
  const bool xtc = FsHelpers::hasXtcExtension(source);
  bool same = false;
  if (from == to || !Storage.compareFatPaths(oldBookmark, newBookmark.c_str(), same) || (!xtc && same) ||
      !hasUniqueLegacyPaths("/", source, from, to, oldBookmark, newBookmark, 0))
    return false;

  HalFile plan = Storage.open(planPath.c_str(), O_WRONLY | O_CREAT | O_EXCL);
  if (!plan) return false;
  for (const char* prefix : CACHE_PREFIXES) {
    const auto oldCache = cacheRoot(prefix, from);
    const auto newCache = cacheRoot(prefix, to);
    if (!noCssPublicationArtifacts(oldCache) || !noCssPublicationArtifacts(newCache)) return false;
    const auto state = presence(oldCache);
    if (state != Presence::Absent &&
        (state != Presence::Directory || !addTree(plan, oldCache, newCache, 0, work)))
      return false;
  }
  if (!xtc) {
    // Legacy flattened names cannot prove which book owns them. Moving or
    // deleting one would silently attribute a potentially unrelated record.
    for (const auto* legacy : {&oldBookmark, &newBookmark})
      for (const char* suffix : {"", ".tmp", ".bak", ".owner", ".0", ".1"})
        if (presence(*legacy + suffix) != Presence::Absent) return false;
    const auto oldOwned = BookmarkUtil::getOwnedBookmarkPath(source);
    const auto newOwned = BookmarkUtil::getOwnedBookmarkPath(destination);
    for (const auto* base : {&oldOwned, &newOwned})
      for (const char* suffix : {"", ".tmp", ".bak"})
        if (presence(*base + suffix) != Presence::Absent) return false;
    if (!stageBookmarkOwner(plan, directory, source, destination, oldOwned, newOwned, work)) return false;
    for (const char* suffix : {".0", ".1"})
      if (!addOptional(plan, oldOwned + suffix, newOwned + suffix, work)) return false;
    const auto oldClip = "/.crosspoint/clippings/epub_" + std::to_string(from) + ".bin";
    const auto newClip = "/.crosspoint/clippings/epub_" + std::to_string(to) + ".bin";
    const std::string transactions = "/.crosspoint/clippings/.transactions/";
    for (const auto hash : {from, to})
      if (presence(transactions + "epub_" + std::to_string(hash) + ".bin") != Presence::Absent) return false;
    for (const char* suffix : CLIPPING_SUFFIXES)
      if (!addOptional(plan, oldClip + suffix, newClip + suffix, work)) return false;
  }
  for (const char* suffix : {".key.tmp", ".rights.tmp"})
    if (presence(source + suffix) != Presence::Absent) return false;
  for (const char* suffix : BOOK_SIDECARS)
    if (!addOptional(plan, source + suffix, destination + suffix, work)) return false;
  const char* cachePrefix = xtc ? "xtc_" : "epub_";
  const auto oldCache = cacheRoot(cachePrefix, from);
  const auto newCache = cacheRoot(cachePrefix, to);
  const bool ready = stageReference(plan, Kind::State, directory, oldCache, newCache, work) &&
                     stageReference(plan, Kind::Recents, directory, oldCache, newCache, work) &&
                     addEntry(plan, Kind::File, source, destination, work) && plan.sync();
  return plan.close() && ready && digestFile(planPath.c_str(), work.record.plan, work);
}

enum class Step { Copy, Verify, RollBack, RollBackDirs, Retire, RetireDirs, References };

bool processItem(Step step, const std::string& privatePath, Work& work, HalFile& receipts) {
  const auto& item = work.item;
  const auto& entry = item.entry;
  const bool reference = entry.kind == Kind::State || entry.kind == Kind::Recents;
  if (reference) {
    if (step != Step::References) return true;
    const auto old = privatePath + "/" + referenceName(entry.kind) + ".OLD";
    if (!matches(item.source, entry.digest, work) || !matches(old.c_str(), entry.previous, work)) return false;
    const auto target = presence(item.destination);
    if (target == Presence::Absent) return copyTo(item.source, item.destination, entry.digest, true, work);
    if (target != Presence::File) return false;
    if (matches(item.destination, entry.digest, work)) return independentPrefix(item.source, item.destination, work);
    // The private original and rewritten JSON survive a torn in-place write.
    return ((matches(item.destination, entry.previous, work) &&
             independentPrefix(old.c_str(), item.destination, work)) ||
            independentPrefix(item.source, item.destination, work)) &&
           copyTo(item.source, item.destination, entry.digest, false, work);
  }
  if (step == Step::References) return true;
  const bool directory = entry.kind == Kind::Directory;
  switch (step) {
    case Step::Copy: {
      if (!directory) {
#if defined(SIMULATOR)
        if (!strcmp(item.source, work.record.source)) simulatePowerCut("before-book");
#endif
        return copyTo(item.source, item.destination, entry.digest, true, work, &receipts);
      }
      if (presence(item.destination) != Presence::Absent || !Storage.mkdir(item.destination, false)) return false;
      HalFile created = Storage.open(item.destination);
      const bool saved = created && created.isDirectory() && saveReceipt(receipts, created, entry);
      return created.close() && saved;
    }
    case Step::Verify:
      return directory ? presence(item.destination) == Presence::Directory
                       : presence(item.destination) == Presence::File && matches(item.destination, entry.digest, work);
    case Step::RollBack:
    case Step::RollBackDirs: {
      if (directory != (step == Step::RollBackDirs)) return true;
      const auto target = presence(item.destination);
      if (target == Presence::Absent) return true;
      if (!hasReceipt(receipts, item)) return false;
      if (directory)
        return target == Presence::Directory && independentDirectories(item.source, item.destination) &&
               Storage.rmdir(item.destination);
      return target == Presence::File && presence(item.source) == Presence::File &&
             matches(item.source, entry.digest, work) && independentPrefix(item.source, item.destination, work) &&
             Storage.remove(item.destination);
    }
    case Step::Retire:
    case Step::RetireDirs: {
      if (directory != (step == Step::RetireDirs)) return true;
      if (entry.kind == Kind::BookmarkOwner) {
        const auto oldOwner = BookmarkUtil::getOwnedBookmarkPath(work.record.source) + ".owner";
        const auto oldState = presence(oldOwner);
        if (oldState == Presence::Absent) return true;
        return oldState == Presence::File && matches(oldOwner.c_str(), entry.previous, work) &&
               matches(item.destination, entry.digest, work) && independentFiles(oldOwner.c_str(), item.destination) &&
               Storage.remove(oldOwner.c_str());
      }
      const auto source = presence(item.source);
      if (source == Presence::Absent) return true;
      if (directory)
        return source == Presence::Directory && independentDirectories(item.source, item.destination) &&
               Storage.rmdir(item.source);
      if (source != Presence::File || !matches(item.source, entry.digest, work) ||
          !independentFiles(item.destination, item.source) || !Storage.remove(item.source))
        return false;
#if defined(SIMULATOR)
      simulatePowerCut("retire-file");
#endif
      return true;
    }
    case Step::References:
      return false;
  }
  return false;
}

bool readItem(HalFile& plan, Item& item, uint64_t remaining, uint16_t& recordSize) {
  auto& entry = item.entry;
  if (remaining < sizeof(entry) || plan.read(&entry, sizeof(entry)) != sizeof(entry)) return false;
  const size_t expectedSize = sizeof(entry) + entry.sourceLength + entry.destinationLength + sizeof(recordSize);
  if (!entry.sourceLength || !entry.destinationLength || entry.sourceLength >= MAX_PATH ||
      entry.destinationLength >= MAX_PATH || remaining < expectedSize ||
      (entry.kind != Kind::File && entry.kind != Kind::Directory && entry.kind != Kind::State &&
       entry.kind != Kind::Recents && entry.kind != Kind::BookmarkOwner))
    return false;
  if (plan.read(item.source, entry.sourceLength) != entry.sourceLength ||
      plan.read(item.destination, entry.destinationLength) != entry.destinationLength ||
      plan.read(&recordSize, sizeof(recordSize)) != sizeof(recordSize) || recordSize != expectedSize)
    return false;
  item.source[entry.sourceLength] = '\0';
  item.destination[entry.destinationLength] = '\0';
  return entry.checksum == entryChecksum(entry, item.source, item.destination) &&
         !memchr(item.source, '\0', entry.sourceLength) && !memchr(item.destination, '\0', entry.destinationLength);
}

bool runPlan(const std::string& planPath, const std::string& privatePath, Step step, Work& work) {
  HalFile plan = Storage.open(planPath.c_str());
  if (!plan || plan.isDirectory() || plan.fileSize64() != work.record.plan.size) return false;
  HalFile receipts;
  if (step == Step::Copy || step == Step::RollBack || step == Step::RollBackDirs) {
    const auto path = privatePath + "/COPIES.MET";
    receipts = Storage.open(path.c_str(), step == Step::Copy ? (O_RDWR | O_CREAT | O_EXCL) : O_RDONLY);
    if (step == Step::Copy && !receipts) return false;
  }

  const bool reverse = step == Step::RollBackDirs || step == Step::RetireDirs;
  for (uint64_t remaining = plan.fileSize64(); remaining;) {
    uint16_t recordSize = 0;
    if (reverse) {
      uint16_t previousSize;
      if (remaining < sizeof(previousSize) || !plan.seek64(remaining - sizeof(previousSize)) ||
          plan.read(&previousSize, sizeof(previousSize)) != sizeof(previousSize) ||
          previousSize < sizeof(Entry) + 2 + sizeof(previousSize) || previousSize > remaining ||
          !plan.seek64(remaining - previousSize) || !readItem(plan, work.item, previousSize, recordSize) ||
          recordSize != previousSize)
        return false;
    } else if (!readItem(plan, work.item, remaining, recordSize)) {
      return false;
    }
    remaining -= recordSize;
    if (!processItem(step, privatePath, work, receipts)) return false;
  }
  const bool receiptClosed = !receipts || receipts.close();
  return plan.close() && receiptClosed;
}

bool writeInfo(const std::string& directory, const Record& record) {
  const auto filename = directory + "/INFO.TXT";
  HalFile info = Storage.open(filename.c_str(), O_WRONLY | O_CREAT | O_EXCL);
  if (!info) return false;
  const auto append = [&info](const char* text) {
    const auto size = strlen(text);
    return info.write(reinterpret_cast<const uint8_t*>(text), size) == size;
  };
  const bool wrote = append("Source: ") && append(record.source) && append("\nDestination: ") &&
                     append(record.destination) && append("\n") && info.sync();
  return info.close() && wrote;
}

void cleanup(const std::string& directory) {
  for (const char* name : {"PLAN.MET", "COPIES.MET", "STATE.NEW", "STATE.OLD", "RECENT.NEW", "RECENT.OLD", "BMARK.NEW", "INFO.TXT"})
    Storage.remove((directory + "/" + name).c_str());
  Storage.rmdir(directory.c_str());
}

bool finish(const std::string& plan, const std::string& directory, Work& work) {
  if (!matches(plan.c_str(), work.record.plan, work)) return false;  // Also binds recovery to the original SD card.
  if (work.record.phase == Phase::Copying) {
    if (!runPlan(plan, directory, Step::RollBack, work) || !runPlan(plan, directory, Step::RollBackDirs, work))
      return false;
  } else {
    if (!runPlan(plan, directory, Step::Verify, work) || !runPlan(plan, directory, Step::References, work) ||
        !runPlan(plan, directory, Step::Retire, work) || !runPlan(plan, directory, Step::RetireDirs, work) ||
        !library::markLibraryIndexDirty())
      return false;
  }
  if (!clearRecord()) return false;
  cleanup(directory);
  return true;
}
}  // namespace

bool bookmove::isBook(const char* path) {
  return FsHelpers::hasReflowableBookExtension(path) || FsHelpers::hasXtcExtension(path);
}

bookmove::Result bookmove::move(const std::string& source, const std::string& destination) {
  using Result = bookmove::Result;
  if (source.size() >= MAX_PATH || destination.size() >= MAX_PATH || !protectedpaths::isPluginWritePath(source) ||
      !protectedpaths::isPluginWritePath(destination) || !isBook(source.c_str()) || !isBook(destination.c_str()) ||
      strcasecmp(strrchr(source.c_str(), '.'), strrchr(destination.c_str(), '.')) != 0)
    return Result::Conflict;
  {
    HalStorage::ExclusiveStorage lock;
    auto work = makeUniqueNoThrow<Work>();
    if (!work) return Result::Failed;
    if (readRecord(work->record) != RecordStatus::Missing || ProtectedFileReplacement::hasPending() ||
        LcpInstallJournal::hasPending())
      return Result::RecoveryRequired;
    if (presence(source) != Presence::File) return Result::Conflict;
    if (source == destination) return Result::Moved;
    if (!bookStateDefinitelyAbsent(destination)) return Result::Conflict;

    auto& record = work->record;
    memcpy(record.source, source.c_str(), source.size() + 1);
    memcpy(record.destination, destination.c_str(), destination.size() + 1);
    for (auto& nonce : record.nonce) nonce = esp_random();
    const auto directory = privateDirectory(record);
    const auto plan = directory + "/PLAN.MET";
    if (!Storage.ensureDirectoryExists(ROOT) || !Storage.mkdir(directory.c_str(), false)) return Result::Failed;
    if (!writeInfo(directory, record) || !buildPlan(source, destination, directory, plan, *work)) {
      cleanup(directory);
      return Result::Conflict;
    }
    if (!saveRecord(record)) return Result::RecoveryRequired;
    if (!runPlan(plan, directory, Step::Copy, *work) || !runPlan(plan, directory, Step::Verify, *work)) {
      return finish(plan, directory, *work) ? Result::Failed : Result::RecoveryRequired;
    }
    record.phase = Phase::Committed;
    if (!saveRecord(record)) return Result::RecoveryRequired;
#if defined(SIMULATOR)
    simulatePowerCut("committed");
#endif
    if (!finish(plan, directory, *work)) return Result::RecoveryRequired;
  }
  // The journal has published the on-card files. Keep live UI references in step.
  if (APP_STATE.openEpubPath == source) APP_STATE.openEpubPath = destination;
  const char* prefix = FsHelpers::hasXtcExtension(source) ? "xtc_" : "epub_";
  RECENT_BOOKS.repointAfterMove(source, destination, cacheRoot(prefix, std::hash<std::string>{}(source)),
                                cacheRoot(prefix, std::hash<std::string>{}(destination)));
  return Result::Moved;
}

bookmove::Recovery bookmove::recover() {
  HalStorage::ExclusiveStorage lock;
  auto record = makeUniqueNoThrow<Record>();
  if (!record) return Recovery::Required;
  const auto status = readRecord(*record);
  if (status == RecordStatus::Missing) return Recovery::Ready;
  if (status != RecordStatus::Valid) return Recovery::Required;
  auto work = makeUniqueNoThrow<Work>();
  if (!work) return Recovery::Required;
  work->record = *record;
  record.reset();
  const auto directory = privateDirectory(work->record);
  return finish(directory + "/PLAN.MET", directory, *work) ? Recovery::Ready : Recovery::Required;
}

bool bookmove::pendingInfo(std::string& destination, std::string& directory) {
  auto record = makeUniqueNoThrow<Record>();
  if (!record || readRecord(*record) != RecordStatus::Valid) return false;
  destination = record->destination;
  directory = privateDirectory(*record);
  return true;
}

bool bookmove::discardPendingRecord() {
  HalStorage::ExclusiveStorage lock;
  auto record = makeUniqueNoThrow<Record>();
  return record && clearRecord() && readRecord(*record) == RecordStatus::Missing;
}
