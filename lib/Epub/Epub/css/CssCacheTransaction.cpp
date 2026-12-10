#include "CssCacheTransaction.h"
#include "CssParser.h"

#include <HalStorage.h>
#include <Logging.h>
#include <esp_rom_crc.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <cstdlib>
#include <strings.h>

#if defined(SIMULATOR)
#include <SimulatorStorageRoot.h>
#include "../../../hal/SimulatorFileIdentity.h"
#endif

namespace cssCacheTransaction {
namespace {
constexpr char FINAL[] = "/css_rules.cache";
constexpr char RECEIPT[] = "/css_rules.cache.intent";
constexpr char STAGE[] = "/css_rules.cache.stage";
constexpr char PREVIOUS[] = "/css_rules.cache.previous";
constexpr uint8_t MAGIC[] = {'C', 'S', 'T', '1'};
constexpr uint8_t READY[] = {'R', 'D', 'Y', '1'};
constexpr uint8_t PREVIOUS_CACHE_VERSION = 23;
constexpr size_t HEADER_SIZE = 35;
constexpr uint32_t MAX_CACHE_BYTES = 1024 * 1024;
constexpr size_t MAX_PATH_BYTES = 768;

struct Intent {
  Generation generation{};
  uint32_t oldCluster = 0;
  uint32_t oldSize = 0;
  uint32_t oldCrc = 0;
  bool hadOld = false;
  bool ready = false;
};
enum class State { Missing, Valid, Invalid, Unavailable };
struct FileIdentity { uint32_t cluster = 0, size = 0, crc = 0; };

uint32_t read32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void put32(uint8_t* p, uint32_t value) {
  for (size_t i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (i * 8));
}

bool findKnownNames(const std::string& root, const char* const* names, size_t count, uint8_t& found);
bool cssPathAbsent(const std::string& path) {
  const auto separator = path.rfind('/');
  if (separator == std::string::npos || separator == 0 || separator + 1 == path.size()) return false;
  const auto root = path.substr(0, separator);
  const char* name = path.c_str() + separator + 1;
  uint8_t found = 0;
  return findKnownNames(root, &name, 1, found) && !found;
}

State identify(const std::string& path, FileIdentity& out) {
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return cssPathAbsent(path) ? State::Missing : State::Unavailable;
  if (file.isDirectory() || !file.firstCluster() || file.size() > MAX_CACHE_BYTES) return State::Unavailable;
  out.cluster = file.firstCluster();
  out.size = static_cast<uint32_t>(file.size());
  out.crc = 0;
  uint8_t buffer[256];
  size_t remaining = out.size;
  while (remaining) {
    const auto count = std::min(sizeof(buffer), remaining);
    const int got = file.read(buffer, count);
    if (got <= 0 || static_cast<size_t>(got) > count) return State::Unavailable;
    out.crc = esp_rom_crc32_le(out.crc, buffer, static_cast<uint32_t>(got));
    remaining -= static_cast<size_t>(got);
  }
  return file.close() ? State::Valid : State::Unavailable;
}
bool sameOld(const FileIdentity& file, const Intent& intent) {
  return intent.hadOld && file.cluster == intent.oldCluster && file.size == intent.oldSize && file.crc == intent.oldCrc;
}

State readIntent(const std::string& root, Intent& intent) {
  const auto path = root + RECEIPT;
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return cssPathAbsent(path) ? State::Missing : State::Unavailable;
  uint8_t header[HEADER_SIZE]{};
  const auto baseSize = HEADER_SIZE + root.size() + 4;
  if (file.isDirectory() || (file.size() != baseSize && file.size() != baseSize + sizeof(READY) + 4) ||
      file.read(header, sizeof(header)) != sizeof(header) || memcmp(header, MAGIC, sizeof(MAGIC)))
    return State::Unavailable;
  std::copy(header + 4, header + 20, intent.generation.begin());
  if (std::all_of(intent.generation.begin(), intent.generation.end(), [](uint8_t b) { return b == 0; }))
    return State::Unavailable;
  intent.oldCluster = read32(header + 20);
  intent.oldSize = read32(header + 24);
  intent.oldCrc = read32(header + 28);
  const size_t pathLength = header[32] | (size_t(header[33]) << 8);
  if (header[34] > 1 || pathLength != root.size() || pathLength > MAX_PATH_BYTES) return State::Unavailable;
  intent.hadOld = header[34] != 0;
  if ((intent.hadOld && !intent.oldCluster) || (!intent.hadOld && (intent.oldCluster || intent.oldSize || intent.oldCrc)))
    return State::Unavailable;
  uint32_t crc = esp_rom_crc32_le(0, header, sizeof(header));
  uint8_t buffer[64];
  for (size_t offset = 0; offset < pathLength;) {
    const auto count = std::min(sizeof(buffer), pathLength - offset);
    if (file.read(buffer, count) != static_cast<int>(count) || memcmp(buffer, root.data() + offset, count))
      return State::Unavailable;
    crc = esp_rom_crc32_le(crc, buffer, static_cast<uint32_t>(count));
    offset += count;
  }
  uint8_t stored[4];
  if (file.read(stored, sizeof(stored)) != sizeof(stored) || read32(stored) != crc) return State::Unavailable;
  intent.ready = file.size() == baseSize + sizeof(READY) + 4;
  if (intent.ready) {
    uint8_t ready[sizeof(READY) + 4];
    const uint32_t readyCrc = esp_rom_crc32_le(esp_rom_crc32_le(0, intent.generation.data(), intent.generation.size()),
                                              READY, sizeof(READY));
    if (file.read(ready, sizeof(ready)) != sizeof(ready) || memcmp(ready, READY, sizeof(READY)) ||
        read32(ready + sizeof(READY)) != readyCrc) return State::Unavailable;
  }
  return file.close() ? State::Valid : State::Unavailable;
}

// A matching full generation proves that this is the transaction's staged
// cache. A truncated prefix or a different generation remains unowned.
State inspectNew(const std::string& path, const Generation& generation) {
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return cssPathAbsent(path) ? State::Missing : State::Unavailable;
  if (file.isDirectory() || file.size() < 20 || file.size() > MAX_CACHE_BYTES || !file.firstCluster())
    return State::Unavailable;
  uint8_t header[24]{};
  if (file.read(header, 20) != 20) return State::Unavailable;
  if ((header[0] != CssParser::CSS_CACHE_VERSION && header[0] != PREVIOUS_CACHE_VERSION) ||
      memcmp(header + 4, generation.data(), generation.size()))
    return State::Unavailable;
  if (file.size() < sizeof(header)) return file.close() ? State::Invalid : State::Unavailable;
  if (file.read(header + 20, 4) != 4) return State::Unavailable;
  const uint32_t expected = read32(header + 20);
  uint32_t crc = esp_rom_crc32_le(0, header, 20);
  uint8_t buffer[256];
  size_t remaining = file.size() - sizeof(header);
  while (remaining) {
    const auto count = std::min(sizeof(buffer), remaining);
    const int got = file.read(buffer, count);
    if (got <= 0 || static_cast<size_t>(got) > count) return State::Unavailable;
    crc = esp_rom_crc32_le(crc, buffer, static_cast<uint32_t>(got));
    remaining -= static_cast<size_t>(got);
  }
  if (!file.close()) return State::Unavailable;
  return crc == expected ? State::Valid : State::Invalid;
}

// On FAT, the checked iterator reads identities from validated directory entries.
// The simulator's firstCluster() truncates and folds inode bits, so use the
// exact host device and inode there; failure to stat is never treated as distinct.
struct AliasIdentity {
  uint64_t first = 0;
  uint64_t second = 0;
  bool allocated = false;
};
bool sameIdentity(const AliasIdentity& a, const AliasIdentity& b) {
  return a.allocated && b.allocated && a.first == b.first && a.second == b.second;
}
#if defined(SIMULATOR)
bool hostIdentity(const std::string& path, AliasIdentity& result, bool allowDirectory = false) {
  const auto nativePath = crosspoint_simulator::storageRoot() + path;
  SimulatorFileIdentity identity;
  if (!readSimulatorFileIdentity(nativePath, identity, allowDirectory)) return false;
  result = {identity.device, identity.inode, true};
  return true;
}
#endif
using IdentityVisitor = bool (*)(bool, const AliasIdentity&, void*);
bool visitIdentities(const char* path, IdentityVisitor visitor, void* context) {
#if defined(SIMULATOR)
  struct Scan { const char* path; IdentityVisitor visitor; void* context; } scan{path, visitor, context};
  return Storage.visitDirectoryChecked(path, [](const char* name, bool directory, void* raw) {
    auto& state = *static_cast<Scan*>(raw);
    AliasIdentity identity;
    if (!hostIdentity(std::string(state.path) + "/" + name, identity, directory)) return false;
    return state.visitor(directory, identity, state.context);
  }, &scan);
#else
  struct Scan { IdentityVisitor visitor; void* context; } scan{visitor, context};
  return Storage.visitDirectoryIdentitiesChecked(path, [](bool directory, uint32_t cluster,
                                                           uint64_t size, void* raw) {
    auto& state = *static_cast<Scan*>(raw);
    if (cluster == 1 || (!cluster && (directory || size))) return false;
    return state.visitor(directory, {cluster, 0, cluster != 0}, state.context);
  }, &scan, MAX_SCAN_ENTRIES);
#endif
}

// Opening the two known child directories by name avoids enumerating names in
// the potentially large book root. The raw scan then proves that every root
// names of known directories were checked even when an open failed.
bool directoryIdentity(const std::string& path, AliasIdentity& identity, bool& present) {
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) { present = false; return true; }
  if (!file.isDirectory()) return false;
#if defined(SIMULATOR)
  const bool valid = hostIdentity(path, identity, true);
#else
  const auto cluster = file.firstCluster();
  identity = {cluster, 0, cluster != 0};
  const bool valid = cluster >= 2;
#endif
  present = true;
  return file.close() && valid;
}

bool targetIdentity(const std::string& path, AliasIdentity& identity) {
  if (path.empty()) return true;
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file || file.isDirectory()) return false;
#if defined(SIMULATOR)
  const bool valid = hostIdentity(path, identity);
#else
  const auto cluster = file.firstCluster();
  identity = {cluster, 0, cluster != 0};
  const bool valid = cluster >= 2;
#endif
  return file.close() && valid;
}

bool findKnownNames(const std::string& root, const char* const* names, size_t count, uint8_t& found) {
#if defined(SIMULATOR)
  found = 0;
  uint8_t matches = 0;
  struct Names { const char* const* names; size_t count; uint8_t& matches; size_t entries = 0; } scan{names, count, matches};
  const bool complete = Storage.visitDirectoryChecked(root.c_str(), [](const char* name, bool, void* raw) {
    auto& state = *static_cast<Names*>(raw);
    if (++state.entries > MAX_SCAN_ENTRIES) return false;
    for (size_t i = 0; i < state.count; ++i) if (!strcasecmp(name, state.names[i])) state.matches |= 1u << i;
    return true;
  }, &scan);
  if (!complete) return false;
  found = matches;
  return true;
#else
  return Storage.findAsciiLongNamesChecked(root.c_str(), names, count, found, MAX_SCAN_ENTRIES);
#endif
}

bool scanBook(const std::string& root, const AliasIdentity& first, const AliasIdentity& second, bool preflight) {
  const std::string paths[] = {root + "/sections", root + "/html"};
  AliasIdentity dirs[2];
  bool present[2] = {};
  const char* names[] = {"sections", "html"};
  uint8_t found = 0;
  if (!findKnownNames(root, names, 2, found)) return false;
  if (!directoryIdentity(paths[0], dirs[0], present[0]) ||
      !directoryIdentity(paths[1], dirs[1], present[1]) || sameIdentity(dirs[0], dirs[1]) ||
      bool(found & 1) != present[0] || bool(found & 2) != present[1]) return false;
  struct Root {
    const AliasIdentity* dirs;
    bool* present;
    AliasIdentity first, second;
    size_t entries = 2, dirCount[2] = {}, firstCount = 0, secondCount = 0;
  } state{dirs, present, first, second};
  if (!visitIdentities(root.c_str(), [](bool isDir, const AliasIdentity& id, void* raw) {
        auto& state = *static_cast<Root*>(raw);
        if (++state.entries > MAX_SCAN_ENTRIES) return false;
        if (sameIdentity(id, state.first)) ++state.firstCount;
        if (sameIdentity(id, state.second)) ++state.secondCount;
        if (!isDir) return true;
        for (size_t i = 0; i < 2; ++i) {
          if (state.present[i] && sameIdentity(id, state.dirs[i])) return ++state.dirCount[i] == 1;
        }
        return true;  // Preserve and skip unrecognized subdirectories.
      }, &state)) return false;
  for (size_t i = 0; i < 2; ++i) if (state.dirCount[i] != (present[i] ? 1u : 0u)) return false;
  if (!preflight && (state.firstCount != (first.allocated ? 1u : 0u) ||
                     state.secondCount != (second.allocated ? 1u : 0u))) return false;
  for (size_t i = 0; i < 2; ++i) {
    if (!present[i]) continue;
    struct Nested { AliasIdentity first, second; size_t& entries; } nested{first, second, state.entries};
    if (!visitIdentities(paths[i].c_str(), [](bool isDir, const AliasIdentity& child, void* raw) {
          auto& state = *static_cast<Nested*>(raw);
          (void)isDir;  // Unknown subdirectories are retained without traversal.
          return ++state.entries <= MAX_SCAN_ENTRIES &&
                 !sameIdentity(child, state.first) && !sameIdentity(child, state.second);
        }, &nested)) return false;
  }
  return true;
}

bool canScanAliases(const std::string& root) {
  return scanBook(root, {}, {}, true);
}

bool safeToRemove(const std::string& root, const std::string& firstPath, const std::string& secondPath) {
  AliasIdentity first, second;
  return targetIdentity(firstPath, first) && targetIdentity(secondPath, second) &&
         !sameIdentity(first, second) && scanBook(root, first, second, false);
}

}  // namespace

#if defined(SIMULATOR)
void simulatePowerCut(const char* point) {
  const char* cut = std::getenv("CROSSPOINT_SIM_CSS_CUT");
  if (cut && !strcmp(cut, point)) std::_Exit(86);
}
#define CSS_CUT(point) simulatePowerCut(point)
#else
#define CSS_CUT(point) ((void)0)
#endif

std::string stagePath(const std::string& root) { return root + STAGE; }

bool definitelyAbsent(const std::string& path) { return cssPathAbsent(path); }

bool begin(const std::string& root, const Generation& generation) {
  if (root.empty() || root.size() > MAX_PATH_BYTES || root.find('\0') != std::string::npos ||
      std::all_of(generation.begin(), generation.end(), [](uint8_t b) { return b == 0; })) return false;
  const char* names[] = {RECEIPT + 1, STAGE + 1, PREVIOUS + 1};
  uint8_t found = 0;
  if (!findKnownNames(root, names, 3, found) || found) return false;
  FileIdentity old{};
  const auto state = identify(root + FINAL, old);
  if (state != State::Missing && state != State::Valid) return false;
  // Refuse oversized or structurally uninspectable caches before a receipt
  // can make an otherwise readable previous CSS cache unavailable.
  if (!canScanAliases(root)) return false;
  uint8_t header[HEADER_SIZE]{};
  memcpy(header, MAGIC, sizeof(MAGIC));
  memcpy(header + 4, generation.data(), generation.size());
  put32(header + 20, old.cluster);
  put32(header + 24, old.size);
  put32(header + 28, old.crc);
  header[32] = static_cast<uint8_t>(root.size());
  header[33] = static_cast<uint8_t>(root.size() >> 8);
  header[34] = state == State::Valid ? 1 : 0;
  uint32_t crc = esp_rom_crc32_le(0, header, sizeof(header));
  crc = esp_rom_crc32_le(crc, reinterpret_cast<const uint8_t*>(root.data()), root.size());
  uint8_t stored[4];
  put32(stored, crc);
  const auto path = root + RECEIPT;
  HalFile file = Storage.open(path.c_str(), O_RDWR | O_CREAT | O_EXCL);
  if (!file) return false;
  const bool written = file.write(header, sizeof(header)) == sizeof(header) &&
                       file.write(root.data(), root.size()) == root.size() &&
                       file.write(stored, sizeof(stored)) == sizeof(stored) && file.sync();
  const bool closed = file.close();
  if (!written || !closed) {
    // Created exclusively in this call, before any other transaction file.
    Storage.remove(path.c_str());
    return false;
  }
  CSS_CUT("after-receipt");
  return true;
}

bool markReady(const std::string& root, const Generation& generation) {
  Intent intent;
  if (readIntent(root, intent) != State::Valid || intent.ready || intent.generation != generation ||
      inspectNew(root + STAGE, generation) != State::Valid) return false;
  const auto path = root + RECEIPT;
  const auto old = root + FINAL;
  FileIdentity current{};
  const auto status = identify(old, current);
  if ((intent.hadOld && (status != State::Valid || !sameOld(current, intent))) ||
      (!intent.hadOld && status != State::Missing) ||
      !safeToRemove(root, intent.hadOld ? old : std::string{}, path)) return false;
  HalFile file = Storage.open(path.c_str(), O_RDWR);
  if (!file || !file.seek(file.size())) return false;
  uint8_t ready[sizeof(READY) + 4];
  memcpy(ready, READY, sizeof(READY));
  const uint32_t crc = esp_rom_crc32_le(esp_rom_crc32_le(0, generation.data(), generation.size()),
                                         READY, sizeof(READY));
  put32(ready + sizeof(READY), crc);
  const bool written = file.write(ready, sizeof(ready)) == sizeof(ready) && file.sync();
  const bool closed = file.close();
  if (written && closed) CSS_CUT("after-ready");
  return written && closed;
}

static bool recoverImpl(const std::string& root, bool preflighted) {
  if (root.empty()) return false;
  // One checked directory scan handles the common no-transaction case;
  // avoid several separate FAT scans on every ordinary warm open.
  struct Artifacts { bool receipt = false, stage = false, previous = false; } found;
  const char* names[] = {RECEIPT + 1, STAGE + 1, PREVIOUS + 1};
  uint8_t matches = 0;
  if (!findKnownNames(root, names, 3, matches)) return false;
  found.receipt = matches & 1; found.stage = matches & 2; found.previous = matches & 4;
  const auto stage = root + STAGE;
  const auto previous = root + PREVIOUS;
  const auto final = root + FINAL;
  if (!found.receipt) return !found.stage && !found.previous;
  Intent intent;
  const auto receipt = readIntent(root, intent);
  if (receipt != State::Valid) return false;

  // The caller may reuse the checks immediately performed by markReady only
  // while retaining the same exclusive storage lock.
  auto staged = preflighted ? State::Valid : inspectNew(stage, intent.generation);
  if (staged == State::Unavailable) return false;
  // Without a durable ready stamp, the stage may not have reached storage
  // even when a read from cache happens to show a valid checksum.
  if (staged == State::Valid && !intent.ready) staged = State::Invalid;
  FileIdentity finalIdentity{}, previousIdentity{};
  const auto finalState = identify(final, finalIdentity);
  const auto previousState = identify(previous, previousIdentity);
  if (finalState == State::Unavailable || previousState == State::Unavailable) return false;
  const bool finalOld = finalState == State::Valid && sameOld(finalIdentity, intent);
  const bool previousOld = previousState == State::Valid && sameOld(previousIdentity, intent);
  const bool finalNew = finalState == State::Valid && inspectNew(final, intent.generation) == State::Valid;
  if ((finalState == State::Valid && !finalOld && !finalNew) ||
      (previousState == State::Valid && !previousOld) || (finalOld && previousOld)) return false;

  if (staged == State::Invalid) {
    const bool oldStillCurrent = intent.hadOld && finalOld && previousState == State::Missing;
    const bool oldNeedsRestore = intent.hadOld && finalState == State::Missing && previousOld;
    const bool noOld = !intent.hadOld && finalState == State::Missing && previousState == State::Missing;
    if (!oldStillCurrent && !oldNeedsRestore && !noOld) return false;
    const auto receiptPath = root + RECEIPT;
    if (!safeToRemove(root, stage, receiptPath) || !Storage.remove(stage.c_str())) return false;
    if (finalState == State::Missing && previousOld && !Storage.rename(previous.c_str(), final.c_str())) return false;
    if (intent.hadOld && !finalOld && !previousOld) return false;
    return Storage.remove(receiptPath.c_str());
  }
  if (staged == State::Valid) {
    if (finalNew) return false;  // A duplicate may alias the published file.
    if (intent.hadOld && finalOld && previousState == State::Missing) {
      if (!Storage.rename(final.c_str(), previous.c_str())) return false;
      CSS_CUT("after-old-rename");
    } else if (intent.hadOld && !(finalState == State::Missing && previousOld)) {
      return false;
    } else if (!intent.hadOld && (finalState != State::Missing || previousState != State::Missing)) {
      return false;
    }
    if (!Storage.rename(stage.c_str(), final.c_str())) return false;
    CSS_CUT("after-new-rename");
  } else {
    if (finalState == State::Missing && previousOld) {
      if (!Storage.rename(previous.c_str(), final.c_str())) return false;
    } else if (intent.hadOld && !finalOld && !finalNew) {
      return false;
    } else if (!intent.hadOld && finalState != State::Missing && !finalNew) {
      return false;
    }
  }
  const bool hasPrevious = !cssPathAbsent(previous);
  const auto receiptPath = root + RECEIPT;
  if (!preflighted && !safeToRemove(root, hasPrevious ? previous : std::string{}, receiptPath)) return false;
  if (hasPrevious && !Storage.remove(previous.c_str())) return false;
  CSS_CUT("after-backup-remove");
  const bool removed = Storage.remove(receiptPath.c_str());
  if (removed) CSS_CUT("after-receipt-remove");
  return removed;
}
bool recover(const std::string& root) { return recoverImpl(root, false); }
bool finishReadyUnderLock(const std::string& root) { return recoverImpl(root, true); }
}  // namespace cssCacheTransaction
