#include "BookOwnerRegistry.h"

#include <HalStorage.h>
#include <Memory.h>
#include <esp_random.h>
#include <nvs.h>
#include <strings.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "util/StoragePathUtils.h"
#include "util/TaskWatchdog.h"

namespace bookowner {
namespace {
constexpr char DIRECTORY[] = "/.crosspoint/.bookowners";
constexpr char LEDGER[] = "/.crosspoint/.bookowners/OWNERS.DAT";
constexpr char NAMESPACE[] = "xpowners";
constexpr char KEY[] = "root";
constexpr uint8_t HEADER_MAGIC[] = {'B', 'O', 'H', '1'};
constexpr uint8_t ROOT_MAGIC[] = {'B', 'O', 'R', '1'};
constexpr uint8_t RECORD_MAGIC[] = {'B', 'O', 'E', '1'};

// Byte arrays make the on-card and NVS layouts independent of ABI padding.
struct Header {
  uint8_t magic[4];
  uint8_t nonce[16];
  uint8_t checksum[4];
};
struct Root {
  uint8_t magic[4];
  uint8_t nonce[16];
  uint8_t length[8];
  uint8_t ledgerChecksum[4];
  uint8_t checksum[4];
};
enum class Operation : uint8_t { Claim = 1, Move = 2, AssociationBegin = 3, AssociationCancel = 4 };
struct Record {
  uint8_t magic[4];
  uint8_t operation;
  uint8_t reserved[3];
  char from[MAX_BOOK_PATH];
  char to[MAX_BOOK_PATH];
  char cachePath[MAX_CACHE_PATH];
  char bookmarkPath[MAX_BOOKMARK_PATH];
  char clippingPath[MAX_CLIPPING_PATH];
  uint8_t owner[16];
  uint8_t digest[32];
  uint8_t contentSize[8];
  uint8_t checksum[4];
};
static_assert(sizeof(Header) == 24 && sizeof(Root) == 36);
static_assert(sizeof(Record) == 1860);

uint32_t crcUpdate(uint32_t crc, const uint8_t* data, size_t size) {
  while (size--) {
    crc ^= *data++;
    for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
  }
  return crc;
}
uint32_t checksum(const void* data, size_t size) {
  return crcUpdate(0xffffffffu, static_cast<const uint8_t*>(data), size) ^ 0xffffffffu;
}
uint32_t read32(const uint8_t* data) {
  return static_cast<uint32_t>(data[0]) | static_cast<uint32_t>(data[1]) << 8 | static_cast<uint32_t>(data[2]) << 16 |
         static_cast<uint32_t>(data[3]) << 24;
}
void write32(uint8_t* data, uint32_t value) {
  for (size_t i = 0; i < 4; ++i) data[i] = static_cast<uint8_t>(value >> (i * 8));
}
uint64_t read64(const uint8_t* data) {
  uint64_t result = 0;
  for (size_t i = 0; i < 8; ++i) result |= static_cast<uint64_t>(data[i]) << (i * 8);
  return result;
}
void write64(uint8_t* data, uint64_t value) {
  for (size_t i = 0; i < 8; ++i) data[i] = static_cast<uint8_t>(value >> (i * 8));
}

bool nonzero(const uint8_t* data, size_t size) {
  while (size--)
    if (*data++) return true;
  return false;
}

// FAT's Unicode folding and short-name aliases need checked filesystem
// canonicalization. Until that contract is provided, reject these names.
bool supportedPath(const char* path, size_t capacity) {
  if (!path || !memchr(path, '\0', capacity) || path[0] != '/' || !path[1]) return false;
  size_t start = 1;
  for (size_t i = 1;; ++i) {
    const auto c = static_cast<unsigned char>(path[i]);
    if (c >= 0x80 || (c && (c < 0x20 || c == 0x7f || c == '\\' || c == '~' || c == ':' || c == '*' || c == '?' ||
                            c == '"' || c == '<' || c == '>' || c == '|')))
      return false;
    if (c != '/' && c != 0) continue;
    if (i == start || path[start] == ' ' || path[i - 1] == ' ' || path[i - 1] == '.') return false;
    if (!c) return true;
    start = i + 1;
  }
}
bool samePath(const char* a, const char* b) { return !strcasecmp(a, b); }
bool prefix(const char* path, const char* expected) { return !strncasecmp(path, expected, strlen(expected)); }
bool legacyCachePath(const char* path) {
  const char* digits = nullptr;
  if (prefix(path, "/.crosspoint/epub_")) digits = path + strlen("/.crosspoint/epub_");
  if (prefix(path, "/.crosspoint/xtc_")) digits = path + strlen("/.crosspoint/xtc_");
  if (!digits || *digits < '0' || *digits > '9') return false;
  while (*digits >= '0' && *digits <= '9') ++digits;
  return !*digits;
}
bool legacyBookmarkPath(const char* path) {
  constexpr char ROOT[] = "/.crosspoint/bookmarks/";
  if (!prefix(path, ROOT)) return false;
  const char* name = path + sizeof(ROOT) - 1;
  const size_t length = strlen(name);
  return length > 5 && !strchr(name, '/') && !strcasecmp(name + length - 5, ".json");
}
bool legacyClippingPath(const char* path) {
  constexpr char ROOT[] = "/.crosspoint/clippings/epub_";
  if (!prefix(path, ROOT)) return false;
  const char* digits = path + sizeof(ROOT) - 1;
  if (*digits < '0' || *digits > '9') return false;
  while (*digits >= '0' && *digits <= '9') ++digits;
  return !strcasecmp(digits, ".bin");
}

bool validKeys(const Binding& binding) {
  return supportedPath(binding.cachePath.data(), binding.cachePath.size()) &&
         legacyCachePath(binding.cachePath.data()) &&
         supportedPath(binding.bookmarkPath.data(), binding.bookmarkPath.size()) &&
         legacyBookmarkPath(binding.bookmarkPath.data()) &&
         supportedPath(binding.clippingPath.data(), binding.clippingPath.size()) &&
         legacyClippingPath(binding.clippingPath.data());
}
bool validBinding(const Binding& binding) {
  return supportedPath(binding.path.data(), binding.path.size()) && validKeys(binding) &&
         nonzero(binding.owner.data(), binding.owner.size()) && nonzero(binding.digest.data(), binding.digest.size());
}
bool sameOwner(const uint8_t* a, const OwnerId& b) { return !memcmp(a, b.data(), b.size()); }

enum class RootStatus { Missing, Valid, Error };
RootStatus readRoot(Root& root) {
  nvs_handle_t handle;
  esp_err_t rc = nvs_open(NAMESPACE, NVS_READONLY, &handle);
  if (rc == ESP_ERR_NVS_NOT_FOUND) return RootStatus::Missing;
  if (rc != ESP_OK) return RootStatus::Error;
  size_t size = sizeof(root);
  rc = nvs_get_blob(handle, KEY, &root, &size);
  nvs_close(handle);
  if (rc == ESP_ERR_NVS_NOT_FOUND) return RootStatus::Missing;
  if (rc != ESP_OK || size != sizeof(root) || memcmp(root.magic, ROOT_MAGIC, sizeof(root.magic)) ||
      !nonzero(root.nonce, sizeof(root.nonce)) || read32(root.checksum) != checksum(&root, offsetof(Root, checksum)))
    return RootStatus::Error;
  const uint64_t length = read64(root.length);
  if (length < sizeof(Header) || (length - sizeof(Header)) % sizeof(Record)) return RootStatus::Error;
  return RootStatus::Valid;
}
bool writeRoot(Root& root) {
  write32(root.checksum, checksum(&root, offsetof(Root, checksum)));
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
  const bool ok = nvs_set_blob(handle, KEY, &root, sizeof(root)) == ESP_OK && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}
bool noUnknownStore() { return isPathDefinitelyAbsent(DIRECTORY) || isPathDefinitelyAbsent("/.crosspoint"); }

void bindingFrom(const Record& record, Binding& out) {
  memcpy(out.path.data(), record.to, out.path.size());
  memcpy(out.cachePath.data(), record.cachePath, out.cachePath.size());
  memcpy(out.bookmarkPath.data(), record.bookmarkPath, out.bookmarkPath.size());
  memcpy(out.clippingPath.data(), record.clippingPath, out.clippingPath.size());
  memcpy(out.owner.data(), record.owner, out.owner.size());
  memcpy(out.digest.data(), record.digest, out.digest.size());
  out.contentSize = read64(record.contentSize);
}
void recordFrom(const Binding& binding, Record& record) {
  memcpy(record.magic, RECORD_MAGIC, sizeof(record.magic));
  // Records are zero-initialized; do not persist unused bytes after a name.
  memcpy(record.to, binding.path.data(), strlen(binding.path.data()) + 1);
  memcpy(record.cachePath, binding.cachePath.data(), strlen(binding.cachePath.data()) + 1);
  memcpy(record.bookmarkPath, binding.bookmarkPath.data(), strlen(binding.bookmarkPath.data()) + 1);
  memcpy(record.clippingPath, binding.clippingPath.data(), strlen(binding.clippingPath.data()) + 1);
  memcpy(record.owner, binding.owner.data(), sizeof(record.owner));
  memcpy(record.digest, binding.digest.data(), sizeof(record.digest));
  write64(record.contentSize, binding.contentSize);
}
bool zeroTail(const char* value, size_t size) {
  const auto* end = static_cast<const char*>(memchr(value, '\0', size));
  if (!end) return false;
  for (const char* p = end + 1; p < value + size; ++p)
    if (*p) return false;
  return true;
}
bool validRecord(const Record& record) {
  if (memcmp(record.magic, RECORD_MAGIC, sizeof(record.magic)) || record.reserved[1] || record.reserved[2] ||
      read32(record.checksum) != checksum(&record, offsetof(Record, checksum)) ||
      !zeroTail(record.from, sizeof(record.from)) || !zeroTail(record.to, sizeof(record.to)) ||
      !zeroTail(record.cachePath, sizeof(record.cachePath)) ||
      !zeroTail(record.bookmarkPath, sizeof(record.bookmarkPath)) ||
      !zeroTail(record.clippingPath, sizeof(record.clippingPath)))
    return false;
  const auto operation = static_cast<Operation>(record.operation);
  if (operation != Operation::Claim && operation != Operation::Move && operation != Operation::AssociationBegin &&
      operation != Operation::AssociationCancel)
    return false;
  const bool association = operation == Operation::AssociationBegin || operation == Operation::AssociationCancel;
  if (association ? (!record.reserved[0] || (record.reserved[0] & ~ALL_ASSOCIATION_ITEMS)) : record.reserved[0])
    return false;
  if (operation != Operation::Move && record.from[0]) return false;
  if (!supportedPath(record.to, sizeof(record.to))) return false;
  if (operation == Operation::Move &&
      (!supportedPath(record.from, sizeof(record.from)) || samePath(record.from, record.to)))
    return false;
  // Validate without placing a second path-sized object on the stack.
  return supportedPath(record.cachePath, sizeof(record.cachePath)) && legacyCachePath(record.cachePath) &&
         supportedPath(record.bookmarkPath, sizeof(record.bookmarkPath)) && legacyBookmarkPath(record.bookmarkPath) &&
         supportedPath(record.clippingPath, sizeof(record.clippingPath)) && legacyClippingPath(record.clippingPath) &&
         nonzero(record.owner, sizeof(record.owner)) && nonzero(record.digest, sizeof(record.digest));
}

using Visitor = void (*)(const Record&, void*);
Result scan(const Root& root, Visitor visitor, void* context) {
  HalFile file = Storage.open(LEDGER);
  if (!file || file.isDirectory() || file.fileSize64() < read64(root.length)) return Result::Unavailable;
  Header header{};
  if (file.read(&header, sizeof(header)) != static_cast<int>(sizeof(header)) ||
      memcmp(header.magic, HEADER_MAGIC, sizeof(header.magic)) ||
      memcmp(header.nonce, root.nonce, sizeof(header.nonce)) ||
      read32(header.checksum) != checksum(&header, offsetof(Header, checksum)))
    return Result::Unavailable;
  auto record = makeUniqueNoThrow<Record>();
  if (!record) return Result::Unavailable;
  uint32_t crc = crcUpdate(0xffffffffu, reinterpret_cast<const uint8_t*>(&header), sizeof(header));
  uint64_t remaining = read64(root.length) - sizeof(header);
  TaskWatchdogYield watchdog;
  while (remaining) {
    watchdog.tick();
    if (file.read(record.get(), sizeof(*record)) != static_cast<int>(sizeof(*record)) || !validRecord(*record))
      return Result::Unavailable;
    crc = crcUpdate(crc, reinterpret_cast<const uint8_t*>(record.get()), sizeof(*record));
    if (visitor) visitor(*record, context);
    remaining -= sizeof(*record);
  }
  if (!file.close() || (crc ^ 0xffffffffu) != read32(root.ledgerChecksum)) return Result::Unavailable;
  return Result::Ok;
}

Result load(Root& root) {
  switch (readRoot(root)) {
    case RootStatus::Missing:
      return noUnknownStore() ? Result::NotInitialized : Result::Unavailable;
    case RootStatus::Error:
      return Result::Unavailable;
    case RootStatus::Valid:
      return Result::Ok;
  }
  return Result::Unavailable;
}

Result append(Root& root, Record& record) {
  const uint64_t oldLength = read64(root.length);
  if (oldLength > UINT32_MAX - sizeof(record)) return Result::Unavailable;
  write32(record.checksum, checksum(&record, offsetof(Record, checksum)));
  HalFile file = Storage.open(LEDGER, O_WRONLY);
  // A longer file can be an interrupted append or externally changed data.
  // Keep its bytes and require explicit recovery rather than truncating it.
  if (!file || file.isDirectory() || file.fileSize64() != oldLength || !file.seek(static_cast<uint32_t>(oldLength)))
    return Result::Unavailable;
  const bool wrote = file.write(reinterpret_cast<const uint8_t*>(&record), sizeof(record)) == sizeof(record);
  if (!file.close() || !wrote) return Result::Unavailable;
  file = Storage.open(LEDGER);
  if (!file || file.isDirectory() || file.fileSize64() != oldLength + sizeof(record) ||
      !file.seek(static_cast<uint32_t>(oldLength)))
    return Result::Unavailable;
  uint8_t verify[128];
  const auto* expected = reinterpret_cast<const uint8_t*>(&record);
  for (size_t offset = 0; offset < sizeof(record);) {
    const size_t count = sizeof(record) - offset < sizeof(verify) ? sizeof(record) - offset : sizeof(verify);
    if (file.read(verify, count) != static_cast<int>(count) || memcmp(verify, expected + offset, count))
      return Result::Unavailable;
    offset += count;
  }
  if (!file.close()) return Result::Unavailable;
  const uint32_t crc =
      crcUpdate(read32(root.ledgerChecksum) ^ 0xffffffffu, reinterpret_cast<const uint8_t*>(&record), sizeof(record)) ^
      0xffffffffu;
  write64(root.length, oldLength + sizeof(record));
  write32(root.ledgerChecksum, crc);
  return writeRoot(root) ? Result::Ok : Result::Unavailable;
}

struct PathQuery {
  const char* path;
  Binding* binding;
  Result result = Result::Missing;
};
void findPath(const Record& record, void* context) {
  auto& query = *static_cast<PathQuery*>(context);
  if (record.operation == static_cast<uint8_t>(Operation::AssociationBegin) ||
      record.operation == static_cast<uint8_t>(Operation::AssociationCancel))
    return;
  if (record.operation == static_cast<uint8_t>(Operation::Move) && samePath(record.from, query.path)) {
    query.result = Result::Retired;
    if (query.binding) bindingFrom(record, *query.binding);
  }
  if (samePath(record.to, query.path)) {
    query.result = Result::Ok;
    if (query.binding) bindingFrom(record, *query.binding);
  }
}
struct AssociationQuery {
  const OwnerId* owner;
  uint8_t pending = 0;
};
void findAssociation(const Record& record, void* context) {
  auto& query = *static_cast<AssociationQuery*>(context);
  if (!sameOwner(record.owner, *query.owner)) return;
  if (record.operation == static_cast<uint8_t>(Operation::AssociationBegin)) query.pending |= record.reserved[0];
  if (record.operation == static_cast<uint8_t>(Operation::AssociationCancel)) query.pending &= ~record.reserved[0];
}
struct ReservationQuery {
  const Binding* candidate;
  OwnerId owner{};
  bool found = false;
  bool conflict = false;
  bool ownerUsed = false;
};
void findReservation(const Record& record, void* context) {
  auto& query = *static_cast<ReservationQuery*>(context);
  if (sameOwner(record.owner, query.candidate->owner)) query.ownerUsed = true;
  if (!samePath(record.cachePath, query.candidate->cachePath.data()) &&
      !samePath(record.bookmarkPath, query.candidate->bookmarkPath.data()) &&
      !samePath(record.clippingPath, query.candidate->clippingPath.data()))
    return;
  if (query.found && !sameOwner(record.owner, query.owner)) query.conflict = true;
  memcpy(query.owner.data(), record.owner, query.owner.size());
  query.found = true;
}
}  // namespace

Result initialize() {
  [[maybe_unused]] HalStorage::ExclusiveStorage lock;
  Root root{};
  const auto status = load(root);
  if (status == Result::Ok) return scan(root, nullptr, nullptr) == Result::Ok ? Result::Conflict : Result::Unavailable;
  if (status != Result::NotInitialized) return status;
  HalFile base = Storage.open("/.crosspoint");
  if (!base || !base.isDirectory() || !base.close() || !Storage.mkdir(DIRECTORY, false)) return Result::Unavailable;
  Header header{};
  memcpy(header.magic, HEADER_MAGIC, sizeof(header.magic));
  for (size_t i = 0; i < sizeof(header.nonce); i += 4) write32(header.nonce + i, esp_random());
  if (!nonzero(header.nonce, sizeof(header.nonce))) return Result::Unavailable;
  write32(header.checksum, checksum(&header, offsetof(Header, checksum)));
  HalFile file = Storage.open(LEDGER, O_WRONLY | O_CREAT | O_EXCL);
  if (!file) return Result::Unavailable;
  const bool wrote = file.write(reinterpret_cast<const uint8_t*>(&header), sizeof(header)) == sizeof(header);
  if (!file.close() || !wrote) return Result::Unavailable;
  file = Storage.open(LEDGER);
  Header verified{};
  if (!file || file.isDirectory() || file.fileSize64() != sizeof(header) ||
      file.read(&verified, sizeof(verified)) != static_cast<int>(sizeof(verified)) ||
      memcmp(&header, &verified, sizeof(header)) || !file.close())
    return Result::Unavailable;
  memcpy(root.magic, ROOT_MAGIC, sizeof(root.magic));
  memcpy(root.nonce, header.nonce, sizeof(root.nonce));
  write64(root.length, sizeof(header));
  write32(root.ledgerChecksum, checksum(&header, sizeof(header)));
  return writeRoot(root) ? Result::Ok : Result::Unavailable;
}

Result status() {
  [[maybe_unused]] HalStorage::ExclusiveStorage lock;
  Root root{};
  return load(root);
}

Result lookup(const std::string& path, Binding& result) {
  if (path.size() >= MAX_BOOK_PATH || path.find('\0') != std::string::npos ||
      !supportedPath(path.c_str(), path.size() + 1))
    return Result::Invalid;
  [[maybe_unused]] HalStorage::ExclusiveStorage lock;
  Root root{};
  const auto status = load(root);
  if (status != Result::Ok) return status;
  auto candidate = makeUniqueNoThrow<Binding>();
  if (!candidate) return Result::Unavailable;
  PathQuery query{path.c_str(), candidate.get()};
  if (scan(root, findPath, &query) != Result::Ok) return Result::Unavailable;
  if (query.result == Result::Ok || query.result == Result::Retired) result = *candidate;
  return query.result;
}

Result lookupReservation(const Binding& candidate, OwnerId& owner) {
  if (!validKeys(candidate)) return Result::Invalid;
  [[maybe_unused]] HalStorage::ExclusiveStorage lock;
  Root root{};
  const auto status = load(root);
  if (status != Result::Ok) return status;
  ReservationQuery query{&candidate};
  if (scan(root, findReservation, &query) != Result::Ok) return Result::Unavailable;
  if (query.conflict) return Result::Conflict;
  if (!query.found) return Result::Missing;
  owner = query.owner;
  return Result::Ok;
}

Result claim(const Binding& binding) {
  if (!validBinding(binding)) return Result::Invalid;
  [[maybe_unused]] HalStorage::ExclusiveStorage lock;
  Root root{};
  const auto status = load(root);
  if (status != Result::Ok) return status;
  PathQuery path{binding.path.data(), nullptr};
  ReservationQuery reservations{&binding};
  struct Queries {
    PathQuery* path;
    ReservationQuery* reservations;
  } queries{&path, &reservations};
  if (scan(
          root,
          [](const Record& entry, void* context) {
            auto& q = *static_cast<Queries*>(context);
            findPath(entry, q.path);
            findReservation(entry, q.reservations);
          },
          &queries) != Result::Ok)
    return Result::Unavailable;
  if (path.result == Result::Ok || reservations.found || reservations.ownerUsed) return Result::Conflict;
  auto record = makeUniqueNoThrow<Record>();
  if (!record) return Result::Unavailable;
  *record = {};
  recordFrom(binding, *record);
  record->operation = static_cast<uint8_t>(Operation::Claim);
  return append(root, *record);
}

Result move(const std::string& from, const std::string& to, const OwnerId& expectedOwner) {
  if (from.size() >= MAX_BOOK_PATH || to.size() >= MAX_BOOK_PATH || from.find('\0') != std::string::npos ||
      to.find('\0') != std::string::npos || !supportedPath(from.c_str(), from.size() + 1) ||
      !supportedPath(to.c_str(), to.size() + 1) || samePath(from.c_str(), to.c_str()) ||
      !nonzero(expectedOwner.data(), expectedOwner.size()))
    return Result::Invalid;
  [[maybe_unused]] HalStorage::ExclusiveStorage lock;
  Root root{};
  const auto status = load(root);
  if (status != Result::Ok) return status;
  auto source = makeUniqueNoThrow<Binding>();
  if (!source || to.size() >= source->path.size()) return Result::Unavailable;
  PathQuery sourceQuery{from.c_str(), source.get()};
  PathQuery destinationQuery{to.c_str(), nullptr};
  AssociationQuery association{&expectedOwner};
  struct Queries {
    PathQuery* source;
    PathQuery* destination;
    AssociationQuery* association;
  } queries{&sourceQuery, &destinationQuery, &association};
  if (scan(
          root,
          [](const Record& entry, void* context) {
            auto& q = *static_cast<Queries*>(context);
            findPath(entry, q.source);
            findPath(entry, q.destination);
            findAssociation(entry, q.association);
          },
          &queries) != Result::Ok)
    return Result::Unavailable;
  if (sourceQuery.result != Result::Ok) return sourceQuery.result;
  if (source->owner != expectedOwner || destinationQuery.result == Result::Ok || association.pending)
    return Result::Conflict;
  auto record = makeUniqueNoThrow<Record>();
  if (!record) return Result::Unavailable;
  *record = {};
  recordFrom(*source, *record);
  record->operation = static_cast<uint8_t>(Operation::Move);
  memcpy(record->from, from.c_str(), from.size());
  memset(record->to, 0, sizeof(record->to));
  memcpy(record->to, to.c_str(), to.size());
  return append(root, *record);
}

bool ownerStatePaths(const OwnerId& owner, OwnerStatePaths& paths) {
  if (!nonzero(owner.data(), owner.size())) return false;
  constexpr char HEX[] = "0123456789abcdef";
  char id[33]{};
  for (size_t i = 0; i < owner.size(); ++i) {
    id[i * 2] = HEX[owner[i] >> 4];
    id[i * 2 + 1] = HEX[owner[i] & 15];
  }
  constexpr char ROOT[] = "/.crosspoint/.bookowners/state/";
  std::snprintf(paths.cache.data(), paths.cache.size(), "%s%s/cache", ROOT, id);
  std::snprintf(paths.bookmarks.data(), paths.bookmarks.size(), "%s%s/bookmarks.json", ROOT, id);
  std::snprintf(paths.clippings.data(), paths.clippings.size(), "%s%s/clippings.bin", ROOT, id);
  std::snprintf(paths.key.data(), paths.key.size(), "%s%s/book.key", ROOT, id);
  std::snprintf(paths.rights.data(), paths.rights.size(), "%s%s/book.rights", ROOT, id);
  return true;
}

namespace {
enum class AssociationAction { Read, Begin, Cancel };

Result associationAction(const std::string& path, const OwnerId& owner, AssociationAction action, uint8_t items,
                         uint8_t* pending) {
  if (path.size() >= MAX_BOOK_PATH || path.find('\0') != std::string::npos ||
      !supportedPath(path.c_str(), path.size() + 1) || !nonzero(owner.data(), owner.size()) ||
      (action != AssociationAction::Read && (!items || (items & ~ALL_ASSOCIATION_ITEMS))))
    return Result::Invalid;
  [[maybe_unused]] HalStorage::ExclusiveStorage lock;
  Root root{};
  const auto status = load(root);
  if (status != Result::Ok) return status;
  auto binding = makeUniqueNoThrow<Binding>();
  if (!binding) return Result::Unavailable;
  PathQuery pathQuery{path.c_str(), binding.get()};
  AssociationQuery association{&owner};
  struct Queries {
    PathQuery* path;
    AssociationQuery* association;
  } queries{&pathQuery, &association};
  if (scan(
          root,
          [](const Record& record, void* context) {
            auto& q = *static_cast<Queries*>(context);
            findPath(record, q.path);
            findAssociation(record, q.association);
          },
          &queries) != Result::Ok)
    return Result::Unavailable;
  if (pathQuery.result != Result::Ok) return pathQuery.result;
  if (binding->owner != owner) return Result::Conflict;
  if (action == AssociationAction::Read) {
    *pending = association.pending;
    return Result::Ok;
  }
  const bool requested = action == AssociationAction::Begin;
  if (requested ? ((association.pending & items) == items) : !(association.pending & items)) return Result::Ok;
  auto record = makeUniqueNoThrow<Record>();
  if (!record) return Result::Unavailable;
  *record = {};
  recordFrom(*binding, *record);
  record->operation = static_cast<uint8_t>(requested ? Operation::AssociationBegin : Operation::AssociationCancel);
  record->reserved[0] = items;
  return append(root, *record);
}
}  // namespace

Result beginLegacyAssociation(const std::string& path, const OwnerId& expectedOwner, uint8_t items) {
  return associationAction(path, expectedOwner, AssociationAction::Begin, items, nullptr);
}

Result legacyAssociationPending(const std::string& path, const OwnerId& expectedOwner, uint8_t& items) {
  return associationAction(path, expectedOwner, AssociationAction::Read, 0, &items);
}

Result cancelLegacyAssociation(const std::string& path, const OwnerId& expectedOwner, uint8_t items) {
  return associationAction(path, expectedOwner, AssociationAction::Cancel, items, nullptr);
}
}  // namespace bookowner
