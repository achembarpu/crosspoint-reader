#include "LcpInstallJournal.h"

#include <BookKey.h>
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
#include <cstring>

#include "ProtectedPaths.h"
#include "SafeDownloadFile.h"
#include "util/BookStateGuard.h"
#include "util/StoragePathUtils.h"
#include "util/TaskWatchdog.h"

namespace {
constexpr char ROOT[] = "/.crosspoint/.lcp";
constexpr char NAMESPACE[] = "xplcp";
constexpr char KEY[] = "record";
constexpr uint32_t MAGIC = 0x3150434c;  // LCP1
constexpr size_t MAX_PATH = 512;
constexpr size_t BUFFER_SIZE = 2048;

enum class Phase : uint32_t { Preparing = 1, Ready = 2 };
struct Digest {
  uint64_t size = 0;
  uint8_t hash[32]{};
};
struct Record {
  uint32_t magic = MAGIC;
  Phase phase = Phase::Preparing;
  uint32_t nonce[4]{};
  char destination[MAX_PATH]{};
  Digest book{};
  Digest key{};
  uint32_t checksum = 0;
};
struct Marker {
  uint32_t magic = MAGIC;
  uint32_t nonce[4]{};
  uint32_t checksum = 0;
};

uint32_t checksum(const void* value, size_t length) {
  uint32_t hash = 2166136261u;
  const auto* bytes = static_cast<const uint8_t*>(value);
  for (size_t i = 0; i < length; ++i) hash = (hash ^ bytes[i]) * 16777619u;
  return hash;
}

enum class RecordStatus { Missing, Valid, Error };
RecordStatus readRecord(Record& record) {
  nvs_handle_t handle;
  esp_err_t rc = nvs_open(NAMESPACE, NVS_READONLY, &handle);
  if (rc == ESP_ERR_NVS_NOT_FOUND) return RecordStatus::Missing;
  if (rc != ESP_OK) return RecordStatus::Error;
  size_t size = sizeof(record);
  rc = nvs_get_blob(handle, KEY, &record, &size);
  nvs_close(handle);
  if (rc == ESP_ERR_NVS_NOT_FOUND) return RecordStatus::Missing;
  if (rc != ESP_OK || size != sizeof(record) || record.magic != MAGIC ||
      record.checksum != checksum(&record, offsetof(Record, checksum)) ||
      (record.phase != Phase::Preparing && record.phase != Phase::Ready) ||
      !memchr(record.destination, '\0', sizeof(record.destination)) || record.destination[0] != '/' ||
      protectedpaths::isSensitivePath(record.destination))
    return RecordStatus::Error;
  return RecordStatus::Valid;
}

bool writeRecord(Record& record) {
  record.checksum = checksum(&record, offsetof(Record, checksum));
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
  if (!ok) return false;
  auto check = makeUniqueNoThrow<Record>();
  return check && readRecord(*check) == RecordStatus::Missing;
}

std::string directoryFor(const Record& record) {
  char path[64];
  snprintf(path, sizeof(path), "%s/%08X%08X%08X%08X", ROOT, static_cast<unsigned>(record.nonce[0]),
           static_cast<unsigned>(record.nonce[1]), static_cast<unsigned>(record.nonce[2]),
           static_cast<unsigned>(record.nonce[3]));
  return path;
}

std::string stagedBookFor(const Record& record) { return directoryFor(record) + "/BOOK.EPUB"; }

bool writeChecked(const std::string& path, const uint8_t* bytes, size_t size) {
  HalFile file = Storage.open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL);
  if (!file) return false;
  const bool wrote = file.write(bytes, size) == size;
  if (!file.close() || !wrote) return false;
  file = Storage.open(path.c_str());
  if (!file || file.isDirectory() || file.fileSize64() != size) return false;
  for (size_t i = 0; i < size; ++i)
    if (file.read() != bytes[i]) return false;
  return file.close();
}

bool cardMatches(const Record& record) {
  const std::string path = directoryFor(record) + "/CARD.MET";
  HalFile file = Storage.open(path.c_str());
  if (!file || file.isDirectory() || file.fileSize64() != sizeof(Marker)) return false;
  Marker marker{};
  const int count = file.read(&marker, sizeof(marker));
  return file.close() && count == sizeof(marker) && marker.magic == MAGIC &&
         !memcmp(marker.nonce, record.nonce, sizeof(marker.nonce)) &&
         marker.checksum == checksum(&marker, offsetof(Marker, checksum));
}

bool digestFile(const std::string& path, Digest& digest) {
  HalFile file = Storage.open(path.c_str());
  if (!file || file.isDirectory()) return false;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(BUFFER_SIZE);
  auto hash = makeUniqueNoThrow<wc_Sha256>();
  if (!buffer || !hash || wc_InitSha256(hash.get()) != 0) return false;
  uint64_t remaining = file.fileSize64();
  digest.size = remaining;
  bool ok = true;
  TaskWatchdogYield watchdog;
  while (remaining) {
    watchdog.tick();
    const size_t requested = static_cast<size_t>(std::min<uint64_t>(remaining, BUFFER_SIZE));
    const int n = file.read(buffer.get(), requested);
    if (n <= 0 || static_cast<size_t>(n) > requested ||
        wc_Sha256Update(hash.get(), buffer.get(), static_cast<uint32_t>(n)) != 0) {
      ok = false;
      break;
    }
    remaining -= static_cast<size_t>(n);
  }
  if (ok && wc_Sha256Final(hash.get(), digest.hash) != 0) ok = false;
  wc_Sha256Free(hash.get());
  return file.close() && ok && remaining == 0;
}

bool matches(const std::string& path, const Digest& expected) {
  Digest actual{};
  return digestFile(path, actual) && actual.size == expected.size && !memcmp(actual.hash, expected.hash, 32);
}

bool publicPathsClear(const std::string& path) {
  return isPathDefinitelyAbsent(path) && isPathDefinitelyAbsent(path + ".key") &&
         isPathDefinitelyAbsent(path + ".key.tmp") && isPathDefinitelyAbsent(path + ".rights") &&
         isPathDefinitelyAbsent(path + ".rights.tmp");
}

// The stage remains intact. An existing public file is accepted only if its
// complete digest matches; it is never truncated or removed here.
bool publish(const std::string& source, const std::string& destination, const Digest& expected, bool isBook,
             const void* owner) {
  if (!matches(source, expected) || !Storage.hasExactPathSpelling(destination, true)) return false;
  if (!isPathDefinitelyAbsent(destination)) return matches(destination, expected);
  HalFile input = Storage.open(source.c_str());
  if (!input || input.isDirectory() || input.fileSize64() != expected.size) return false;
  SafeDownloadFile output;
  if (!output.begin(destination, true, isBook ? bookStateDefinitelyAbsent : nullptr, owner)) return false;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(BUFFER_SIZE);
  if (!buffer) return false;
  uint64_t remaining = expected.size;
  TaskWatchdogYield watchdog;
  while (remaining) {
    watchdog.tick();
    const size_t requested = static_cast<size_t>(std::min<uint64_t>(remaining, BUFFER_SIZE));
    const int n = input.read(buffer.get(), requested);
    if (n <= 0 || static_cast<size_t>(n) > requested || output.file().write(buffer.get(), n) != static_cast<size_t>(n))
      return false;
    remaining -= static_cast<size_t>(n);
  }
  if (!input.close() || !output.finish()) return false;
  return matches(destination, expected);
}

void cleanup(const Record& record) {
  if (!cardMatches(record)) return;
  const auto directory = directoryFor(record);
  const auto book = stagedBookFor(record);
  Storage.remove((book + ".key.tmp").c_str());
  Storage.remove((book + ".key").c_str());
  Storage.remove(book.c_str());
  Storage.remove((directory + "/INFO.TXT").c_str());
  Storage.remove((directory + "/CARD.MET").c_str());
  Storage.rmdir(directory.c_str());
}

LcpInstallJournal::Recovery rollForward(Record& record, const void* owner) {
  if (!cardMatches(record)) return LcpInstallJournal::Recovery::RecoveryRequired;
  const std::string destination = record.destination;
  if (!isPathDefinitelyAbsent(destination + ".key.tmp") || !isPathDefinitelyAbsent(destination + ".rights") ||
      !isPathDefinitelyAbsent(destination + ".rights.tmp"))
    return LcpInstallJournal::Recovery::RecoveryRequired;
  const std::string book = stagedBookFor(record);
  const bool bookExists = !isPathDefinitelyAbsent(destination);
  if (bookExists) {
    if (!matches(destination, record.book)) return LcpInstallJournal::Recovery::RecoveryRequired;
    if (isPathDefinitelyAbsent(destination + ".key")) {
      if (!bookStateDefinitelyAbsentExceptBook(destination)) return LcpInstallJournal::Recovery::RecoveryRequired;
    } else if (!matches(destination + ".key", record.key) || !bookStateDefinitelyAbsentExceptBookAndKey(destination)) {
      return LcpInstallJournal::Recovery::RecoveryRequired;
    }
  }
  if (!publish(book, destination, record.book, true, owner) ||
      !publish(book + ".key", destination + ".key", record.key, false, owner))
    return LcpInstallJournal::Recovery::RecoveryRequired;
  if (library::isLibraryBookFile(destination) && !library::markLibraryIndexDirty())
    return LcpInstallJournal::Recovery::RecoveryRequired;
  if (!clearRecord()) return LcpInstallJournal::Recovery::RecoveryRequired;
  cleanup(record);
  return LcpInstallJournal::Recovery::Recovered;
}
}  // namespace

bool LcpInstallJournal::begin(const std::string& destination) {
  HalStorage::ExclusiveStorage storage;
  auto record = makeUniqueNoThrow<Record>();
  if (!record || !transferadmission::tryReserve(this)) return false;
  reserved_ = true;
  if (destination.empty() || destination.size() >= MAX_PATH || destination.front() != '/' ||
      destination.find('\0') != std::string::npos || protectedpaths::isSensitivePath(destination.c_str()) ||
      !Storage.hasExactPathSpelling(destination, true) || !publicPathsClear(destination) ||
      !bookStateDefinitelyAbsent(destination) || readRecord(*record) != RecordStatus::Missing)
    return false;
  *record = Record{};
  memcpy(record->destination, destination.data(), destination.size());
  for (auto& nonce : record->nonce) nonce = esp_random();
  if (!Storage.exists(ROOT) && !Storage.mkdir(ROOT, true) && !Storage.exists(ROOT)) return false;
  if (!writeRecord(*record)) {
    transferadmission::setRecoveryRequired();
    return false;
  }
  preparing_ = true;
  const std::string directory = directoryFor(*record);
  if (!isPathDefinitelyAbsent(directory) || !Storage.mkdir(directory.c_str(), false)) return false;
  Marker marker{};
  memcpy(marker.nonce, record->nonce, sizeof(marker.nonce));
  marker.checksum = checksum(&marker, offsetof(Marker, checksum));
  if (!writeChecked(directory + "/CARD.MET", reinterpret_cast<const uint8_t*>(&marker), sizeof(marker))) return false;
  const std::string info = std::string("CrossPoint interrupted LCP installation\nDestination: ") + destination +
                           "\nBOOK.EPUB and BOOK.EPUB.key are private staged copies. Keep all files.\n";
  if (!writeChecked(directory + "/INFO.TXT", reinterpret_cast<const uint8_t*>(info.data()), info.size())) return false;
  stagedBook_ = stagedBookFor(*record);
  return true;
}

bool LcpInstallJournal::stageKey(const uint8_t* key, const size_t keySize, const int64_t expiresAt) {
  if (!preparing_ || stagedBook_.empty() || !bookkey::write(stagedBook_, key, keySize, expiresAt)) return false;
  uint8_t readKey[bookkey::MAX_KEY_LEN]{};
  int64_t readExpiry = 0;
  const size_t readSize = bookkey::read(stagedBook_, readKey, &readExpiry);
  uint8_t difference = 0;
  if (readSize == keySize)
    for (size_t i = 0; i < keySize; ++i) difference |= readKey[i] ^ key[i];
  volatile uint8_t* wipe = readKey;
  for (size_t i = 0; i < sizeof(readKey); ++i) wipe[i] = 0;
  return readSize == keySize && readExpiry == expiresAt && difference == 0;
}

bool LcpInstallJournal::commit() {
  HalStorage::ExclusiveStorage storage;
  auto record = makeUniqueNoThrow<Record>();
  if (!preparing_ || !record || readRecord(*record) != RecordStatus::Valid || record->phase != Phase::Preparing ||
      !cardMatches(*record) || stagedBook_ != stagedBookFor(*record) || !publicPathsClear(record->destination) ||
      !digestFile(stagedBook_, record->book) || !record->book.size || !digestFile(stagedBook_ + ".key", record->key) ||
      !record->key.size)
    return false;
  record->phase = Phase::Ready;
  if (!writeRecord(*record)) {
    transferadmission::setRecoveryRequired();
    preparing_ = false;
    return false;
  }
  preparing_ = false;
  if (rollForward(*record, this) != Recovery::Recovered) {
    transferadmission::setRecoveryRequired();
    reserved_ = false;
    return false;
  }
  transferadmission::releaseReservation(this);
  reserved_ = false;
  return true;
}

void LcpInstallJournal::abort() {
  if (!preparing_) {
    if (reserved_) transferadmission::releaseReservation(this);
    reserved_ = false;
    return;
  }
  preparing_ = false;
  HalStorage::ExclusiveStorage storage;
  auto record = makeUniqueNoThrow<Record>();
  if (!record || readRecord(*record) != RecordStatus::Valid || record->phase != Phase::Preparing || !clearRecord()) {
    transferadmission::setRecoveryRequired();
    reserved_ = false;
    return;
  }
  cleanup(*record);
  if (reserved_) transferadmission::releaseReservation(this);
  reserved_ = false;
}

LcpInstallJournal::Recovery LcpInstallJournal::recover() {
  HalStorage::ExclusiveStorage storage;
  auto record = makeUniqueNoThrow<Record>();
  if (!record) return Recovery::RecoveryRequired;
  const auto status = readRecord(*record);
  if (status == RecordStatus::Missing) return Recovery::NoPending;
  if (status != RecordStatus::Valid) return Recovery::RecoveryRequired;
  if (record->phase == Phase::Preparing) {
    if (!clearRecord()) return Recovery::RecoveryRequired;
    cleanup(*record);
    return Recovery::Recovered;
  }
  if (!transferadmission::tryReserve(record.get())) return Recovery::RecoveryRequired;
  const auto result = rollForward(*record, record.get());
  transferadmission::releaseReservation(record.get());
  return result;
}

bool LcpInstallJournal::pendingInfo(std::string& destination, std::string& directory) {
  auto record = makeUniqueNoThrow<Record>();
  if (!record || readRecord(*record) != RecordStatus::Valid) return false;
  destination = record->destination;
  directory = directoryFor(*record);
  return true;
}

bool LcpInstallJournal::discardPendingRecord() {
  HalStorage::ExclusiveStorage storage;
  auto record = makeUniqueNoThrow<Record>();
  if (!record) return false;
  const auto status = readRecord(*record);
  return status == RecordStatus::Missing || (clearRecord() && readRecord(*record) == RecordStatus::Missing);
}

bool LcpInstallJournal::hasPending() {
  auto record = makeUniqueNoThrow<Record>();
  return !record || readRecord(*record) != RecordStatus::Missing;
}
