#include "ProtectedFileReplacement.h"

#include <Logging.h>
#include <Memory.h>
#include <esp_random.h>
#include <esp_system.h>
#include <nvs.h>
#include <strings.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>

#include "ProtectedPaths.h"
#include "util/BookStateGuard.h"
#include "util/TaskWatchdog.h"

namespace {
// All files are private, independently allocated and never renamed.
constexpr char DIR[] = "/.crosspoint/.transfer";
constexpr char NVS_NAMESPACE[] = "xptxn";
constexpr char NVS_KEY[] = "record";
constexpr uint32_t MAGIC_V1 = 0x31524658;  // XFR1: no persisted policy
constexpr uint32_t MAGIC_V2 = 0x32524658;  // XFR2: destination flags include the recovery policy
constexpr uint32_t CARD_MAGIC = MAGIC_V1;  // CARD.MET format is unchanged
constexpr uint32_t DESTINATION_EXISTED = 1;
constexpr uint32_t REQUIRE_ABSENT_BOOK_STATE = 2;
constexpr size_t COPY_BUFFER_SIZE = 4096;
constexpr size_t MAX_PATH = 512;

enum class Phase : uint32_t { Preparing = 1, Publishing = 2, Committed = 3, RolledBack = 4 };
struct Digest {
  uint64_t size = 0;
  uint32_t crc = 0;
};
struct Record {
  uint32_t magic = MAGIC_V2;
  Phase phase = Phase::Preparing;
  uint32_t nonce[4]{};
  uint32_t destinationExisted = 0;
  Digest stage{};
  Digest backup{};
  char destination[MAX_PATH]{};
  uint32_t checksum = 0;
};
struct CardRecord {
  uint32_t magic = CARD_MAGIC;
  uint32_t nonce[4]{};
  uint32_t checksum = 0;
};

struct Paths {
  char directory[64]{};
  char marker[80]{};
  char stage[80]{};
  char backup[80]{};
  char info[80]{};
  explicit Paths(const Record& record) {
    snprintf(directory, sizeof(directory), "%s/%08X%08X%08X%08X", DIR, static_cast<unsigned>(record.nonce[0]),
             static_cast<unsigned>(record.nonce[1]), static_cast<unsigned>(record.nonce[2]),
             static_cast<unsigned>(record.nonce[3]));
    snprintf(marker, sizeof(marker), "%s/TXN.MET", directory);
    snprintf(stage, sizeof(stage), "%s/NEW.PRT", directory);
    snprintf(backup, sizeof(backup), "%s/OLD.BAK", directory);
    snprintf(info, sizeof(info), "%s/INFO.TXT", directory);
  }
};

constexpr std::array<uint32_t, 256> makeCrcTable() {
  std::array<uint32_t, 256> table{};
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int j = 0; j < 8; ++j) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
    table[i] = c;
  }
  return table;
}
constexpr auto CRC_TABLE = makeCrcTable();
uint32_t crcUpdate(uint32_t crc, const uint8_t* p, size_t n) {
  while (n--) crc = (crc >> 8) ^ CRC_TABLE[(crc ^ *p++) & 0xff];
  return crc;
}
uint32_t crcBytes(const void* p, size_t n) {
  return crcUpdate(0xffffffffu, static_cast<const uint8_t*>(p), n) ^ 0xffffffffu;
}
bool same(const Digest& a, const Digest& b) { return a.size == b.size && a.crc == b.crc; }

bool isBookPath(const char* path) {
  const char* extension = strrchr(path, '.');
  if (!extension) return false;
  return !strcasecmp(extension, ".epub") || !strcasecmp(extension, ".txt") || !strcasecmp(extension, ".md") ||
         !strcasecmp(extension, ".markdown") || !strcasecmp(extension, ".xtc") || !strcasecmp(extension, ".xtch");
}
bool needsBookStateGuard(const Record& record) {
  return (record.destinationExisted & REQUIRE_ABSENT_BOOK_STATE) ||
         (record.magic == MAGIC_V1 && !(record.destinationExisted & DESTINATION_EXISTED) &&
          isBookPath(record.destination));
}

// NVS is the durable gate. Missing namespace/key means no transaction; any
// other error is uncertain and blocks publication and startup recovery.
enum class RecordStatus { Missing, Valid, Error };
RecordStatus readRecord(Record& record) {
  nvs_handle_t handle;
  esp_err_t rc = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
  if (rc == ESP_ERR_NVS_NOT_FOUND) return RecordStatus::Missing;
  if (rc != ESP_OK) return RecordStatus::Error;
  size_t size = sizeof(record);
  rc = nvs_get_blob(handle, NVS_KEY, &record, &size);
  nvs_close(handle);
  if (rc == ESP_ERR_NVS_NOT_FOUND) return RecordStatus::Missing;
  if (rc != ESP_OK || size != sizeof(record) || (record.magic != MAGIC_V1 && record.magic != MAGIC_V2) ||
      record.checksum != crcBytes(&record, offsetof(Record, checksum)) ||
      !memchr(record.destination, '\0', sizeof(record.destination)) || record.destination[0] != '/' ||
      protectedpaths::isSensitivePath(record.destination) ||
      (record.magic == MAGIC_V1 && record.destinationExisted > DESTINATION_EXISTED) ||
      (record.magic == MAGIC_V2 && (record.destinationExisted & ~(DESTINATION_EXISTED | REQUIRE_ABSENT_BOOK_STATE))) ||
      (record.phase != Phase::Preparing && record.phase != Phase::Publishing && record.phase != Phase::Committed &&
       record.phase != Phase::RolledBack))
    return RecordStatus::Error;
  return RecordStatus::Valid;
}
bool writeRecord(Record& record) {
  record.checksum = crcBytes(&record, offsetof(Record, checksum));
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
  const bool ok = nvs_set_blob(handle, NVS_KEY, &record, sizeof(record)) == ESP_OK && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}
bool clearRecord() {
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
  const esp_err_t erased = nvs_erase_key(handle, NVS_KEY);
  const bool ok = (erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}

bool readDigest(const char* path, Digest& digest, ProtectedFileReplacement::Progress progress = nullptr,
                void* progressContext = nullptr) {
  HalFile input = Storage.open(path);
  if (!input || input.isDirectory()) return false;
  const uint64_t length = input.fileSize64();
  auto buffer = makeUniqueNoThrow<uint8_t[]>(COPY_BUFFER_SIZE);
  if (!buffer) return false;
  uint32_t crc = 0xffffffffu;
  uint64_t remaining = length;
  TaskWatchdogYield watchdog;
  while (remaining) {
    watchdog.tick();
    if (progress) progress(progressContext);
    const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, COPY_BUFFER_SIZE));
    const int n = input.read(buffer.get(), want);
    if (n <= 0 || static_cast<size_t>(n) > want) return false;
    crc = crcUpdate(crc, buffer.get(), static_cast<size_t>(n));
    remaining -= static_cast<size_t>(n);
  }
  if (!input.close()) return false;
  digest.size = length;
  digest.crc = crc ^ 0xffffffffu;
  return true;
}

// A checksum match cannot establish ownership of a public file during
// recovery or substitute for an exact comparison of a staged upload.
bool identicalFiles(const char* first, const char* second, std::optional<uint64_t> expectedSize = std::nullopt) {
  HalFile a = Storage.open(first);
  HalFile b = Storage.open(second);
  if (!a || !b || a.isDirectory() || b.isDirectory()) return false;
  const uint64_t size = a.fileSize64();
  if ((expectedSize && size != *expectedSize) || b.fileSize64() != size) return false;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(COPY_BUFFER_SIZE);
  if (!buffer) return false;
  constexpr size_t half = COPY_BUFFER_SIZE / 2;
  uint64_t remaining = size;
  TaskWatchdogYield watchdog;
  while (remaining) {
    watchdog.tick();
    const size_t count = static_cast<size_t>(std::min<uint64_t>(remaining, half));
    const int n = a.read(buffer.get(), count);
    const int m = b.read(buffer.get() + half, count);
    if (n != static_cast<int>(count) || m != n || memcmp(buffer.get(), buffer.get() + half, count)) return false;
    remaining -= count;
  }
  const bool aClosed = a.close();
  const bool bClosed = b.close();
  return aClosed && bClosed;
}

// The destination is either an exclusive new backup or the existing book.
// Source and destination must have independent FAT cluster chains.
bool copyVerified(const char* source, const char* destination, bool exclusive, const Digest& expected,
                  bool* created = nullptr, ProtectedFileReplacement::Progress progress = nullptr,
                  void* progressContext = nullptr) {
  if (created) *created = false;
  Digest before;
  if (!readDigest(source, before, progress, progressContext) || !same(before, expected)) return false;
  HalFile input = Storage.open(source);
  if (!input || input.isDirectory() || input.fileSize64() != expected.size) return false;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(COPY_BUFFER_SIZE);
  if (!buffer) return false;
  HalFile output = exclusive ? Storage.open(destination, O_WRONLY | O_CREAT | O_EXCL)
                             : Storage.open(destination, O_WRONLY | O_CREAT | O_TRUNC);
  if (!output) return false;
  if (created && exclusive) *created = true;
  uint64_t remaining = expected.size;
  uint32_t crc = 0xffffffffu;
  bool ok = true;
  TaskWatchdogYield watchdog;
  while (remaining) {
    watchdog.tick();
    if (progress) progress(progressContext);
    const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, COPY_BUFFER_SIZE));
    const int n = input.read(buffer.get(), want);
    if (n <= 0 || static_cast<size_t>(n) > want ||
        output.write(buffer.get(), static_cast<size_t>(n)) != static_cast<size_t>(n)) {
      ok = false;
      break;
    }
    crc = crcUpdate(crc, buffer.get(), static_cast<size_t>(n));
    remaining -= static_cast<size_t>(n);
  }
  if (!output.close()) ok = false;
  if (!input.close()) ok = false;
  if (!ok || remaining || (crc ^ 0xffffffffu) != expected.crc) return false;
  buffer.reset();
  Digest copied;
  return readDigest(destination, copied, progress, progressContext) && same(copied, expected);
}

bool cardMatches(const Record& record) {
  const Paths paths(record);
  HalFile file = Storage.open(paths.marker);
  if (!file || file.isDirectory() || file.fileSize64() != sizeof(CardRecord)) return false;
  CardRecord card{};
  const bool ok = file.read(&card, sizeof(card)) == static_cast<int>(sizeof(card)) && file.close();
  return ok && card.magic == CARD_MAGIC && card.checksum == crcBytes(&card, offsetof(CardRecord, checksum)) &&
         memcmp(card.nonce, record.nonce, sizeof(card.nonce)) == 0;
}

// Preserve the target identity even if the NVS record becomes unreadable.
// Escape control characters and backslashes so the path remains unambiguous.
bool writeRecoveryInfo(const Record& record) {
  const Paths paths(record);
  std::string info = "CrossPoint transfer recovery\nDestination: ";
  constexpr char hexDigits[] = "0123456789ABCDEF";
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(record.destination); *p; ++p) {
    const unsigned char c = *p;
    if (c < 0x20 || c == 0x7f || c == '\\') {
      info += "\\x";
      info += hexDigits[c >> 4];
      info += hexDigits[c & 0xf];
    } else {
      info += static_cast<char>(c);
    }
  }
  char details[192];
  snprintf(details, sizeof(details), "\nNEW.PRT: %llu bytes, CRC32 %08lX\n%s: %llu bytes, CRC32 %08lX\n",
           static_cast<unsigned long long>(record.stage.size), static_cast<unsigned long>(record.stage.crc),
           (record.destinationExisted & DESTINATION_EXISTED) ? "OLD.BAK" : "none",
           static_cast<unsigned long long>(record.backup.size), static_cast<unsigned long>(record.backup.crc));
  info += details;
  HalFile file = Storage.open(paths.info, O_WRONLY | O_CREAT | O_EXCL);
  if (!file) return false;
  const bool wrote = file.write(reinterpret_cast<const uint8_t*>(info.data()), info.size()) == info.size();
  if (!file.close() || !wrote) return false;
  HalFile check = Storage.open(paths.info);
  if (!check || check.fileSize64() != info.size()) return false;
  char buffer[128];
  for (size_t offset = 0; offset < info.size();) {
    const size_t count = std::min(sizeof(buffer), info.size() - offset);
    if (check.read(buffer, count) != static_cast<int>(count) || memcmp(buffer, info.data() + offset, count) != 0)
      return false;
    offset += count;
  }
  return check.close();
}

// Clear the durable gate before best-effort cleanup. Every transaction uses
// fresh exclusive short names, so an interrupted cleanup only leaves orphaned
// private files and cannot cause the next replacement to overwrite them.
bool cleanupAndClear(const Record& record) {
  if (!clearRecord()) return false;
  const Paths paths(record);
  Storage.remove(paths.stage);
  Storage.remove(paths.backup);
  Storage.remove(paths.marker);
  Storage.remove(paths.info);
  Storage.rmdir(paths.directory);
  return true;
}
// Only delete a destination created exclusively by this uninterrupted copy.
// A rebooted or externally modified destination is never presumed to be ours.
bool discardFailedNewPublication(Record& record, bool created, ProtectedFileReplacement::CheckAbsent checkAbsent) {
  if (created) Storage.remove(record.destination);
  if (!checkAbsent || !checkAbsent(record.destination)) return false;
  record.phase = Phase::RolledBack;
  return writeRecord(record) && cleanupAndClear(record);
}
}  // namespace

ProtectedFileReplacement::BeginResult ProtectedFileReplacement::begin(const std::string& path, bool existed,
                                                                      CheckAbsent checkAbsent) {
  HalStorage::ExclusiveStorage storage;
  if (active || path.empty() || path.front() != '/' || path.size() >= MAX_PATH ||
      path.find('\0') != std::string::npos || protectedpaths::isSensitivePath(path.c_str()))
    return BeginResult::NotStarted;
  Record record{};
  const RecordStatus status = readRecord(record);
  if (status == RecordStatus::Error || status == RecordStatus::Valid) return BeginResult::RecoveryRequired;
  if (!Storage.hasExactPathSpelling(path, !existed)) return BeginResult::NotStarted;
  if (existed) {
    HalFile original = Storage.open(path.c_str());
    if (!original || original.isDirectory() || !original.close()) return BeginResult::NotStarted;
  } else if (!checkAbsent || !checkAbsent(path)) {
    return BeginResult::NotStarted;
  }
  if (!Storage.exists(DIR) && !Storage.mkdir(DIR, true) && !Storage.exists(DIR)) return BeginResult::NotStarted;

  record = Record{};
  record.destinationExisted = existed ? 1 : 0;
  memcpy(record.destination, path.data(), path.size());
  for (auto& nonce : record.nonce) nonce = esp_random();
  if (!writeRecord(record)) return BeginResult::RecoveryRequired;
  const Paths paths(record);
  if (!Storage.mkdir(paths.directory, false)) return BeginResult::RecoveryRequired;
  CardRecord card{};
  memcpy(card.nonce, record.nonce, sizeof(card.nonce));
  card.checksum = crcBytes(&card, offsetof(CardRecord, checksum));
  HalFile metadata = Storage.open(paths.marker, O_WRONLY | O_CREAT | O_EXCL);
  if (!metadata) return BeginResult::RecoveryRequired;
  const bool wrote = metadata.write(reinterpret_cast<const uint8_t*>(&card), sizeof(card)) == sizeof(card);
  const bool closed = metadata.close();
  if (!wrote || !closed || !cardMatches(record)) return BeginResult::RecoveryRequired;
  staged = Storage.open(paths.stage, O_WRONLY | O_CREAT | O_EXCL);
  if (!staged) return BeginResult::RecoveryRequired;
  active = true;
  return BeginResult::Ready;
}

ProtectedFileReplacement::Result ProtectedFileReplacement::finish(Invalidate invalidate, CheckAbsent checkAbsent,
                                                                  Progress progress, void* progressContext,
                                                                  PrePublish prePublish) {
  return finishImpl(invalidate, checkAbsent, progress, progressContext, prePublish, false);
}

ProtectedFileReplacement::Result ProtectedFileReplacement::finishWebTransfer(Invalidate invalidate,
                                                                             CheckAbsent checkAbsent) {
  return finishImpl(invalidate, checkAbsent, nullptr, nullptr, nullptr, true);
}

ProtectedFileReplacement::Result ProtectedFileReplacement::finishImpl(Invalidate invalidate, CheckAbsent checkAbsent,
                                                                      Progress progress, void* progressContext,
                                                                      PrePublish prePublish, bool guardWebBooks) {
  HalStorage::ExclusiveStorage storage;
  if (!active) return Result::RecoveryRequired;
  active = false;
  const bool stagedClosed = staged.close();
  Record record{};
  if (readRecord(record) != RecordStatus::Valid || record.phase != Phase::Preparing || !cardMatches(record))
    return Result::RecoveryRequired;
  if (!Storage.hasExactPathSpelling(record.destination, !(record.destinationExisted & DESTINATION_EXISTED)))
    return Result::RecoveryRequired;
  const auto abandonPreparing = [&record](Result result = Result::NotInstalled) {
    return cleanupAndClear(record) ? result : Result::RecoveryRequired;
  };
  if (!stagedClosed) return abandonPreparing();
  const Paths paths(record);
  const bool existed = record.destinationExisted & DESTINATION_EXISTED;
  // Admission is rechecked under the storage lock after the upload is complete.
  if (guardWebBooks && isBookPath(record.destination)) {
    if (existed && identicalFiles(record.destination, paths.stage)) return abandonPreparing(Result::Unchanged);
    const auto checkBookState = existed ? bookStateDefinitelyAbsentExceptBook : bookStateDefinitelyAbsent;
    if (!checkBookState(record.destination)) return abandonPreparing(Result::StateConflict);
    record.destinationExisted |= REQUIRE_ABSENT_BOOK_STATE;
  }
  if (!readDigest(paths.stage, record.stage, progress, progressContext)) return abandonPreparing();
  if (existed &&
      (!readDigest(record.destination, record.backup, progress, progressContext) ||
       !copyVerified(record.destination, paths.backup, true, record.backup, nullptr, progress, progressContext)))
    return abandonPreparing();
  if (!writeRecoveryInfo(record)) return abandonPreparing();
  if (prePublish) {
    // Only this named policy has durable recovery semantics.
    if (prePublish != bookStateDefinitelyAbsent || existed || !prePublish(record.destination))
      return abandonPreparing();
    record.destinationExisted |= REQUIRE_ABSENT_BOOK_STATE;
  }
  record.phase = Phase::Publishing;
  if (!writeRecord(record)) return Result::RecoveryRequired;
  if (!invalidate || !invalidate(record.destination)) return Result::RecoveryRequired;
  if (!(record.destinationExisted & DESTINATION_EXISTED) && (!checkAbsent || !checkAbsent(record.destination)))
    return Result::RecoveryRequired;
  bool created = false;
  if (!copyVerified(paths.stage, record.destination, !(record.destinationExisted & DESTINATION_EXISTED), record.stage,
                    &created, progress, progressContext)) {
    if (!(record.destinationExisted & DESTINATION_EXISTED) && discardFailedNewPublication(record, created, checkAbsent))
      return Result::NotInstalled;
    return Result::RecoveryRequired;
  }
  record.phase = Phase::Committed;
  if (!writeRecord(record)) return Result::RecoveryRequired;
  return cleanupAndClear(record) ? Result::Installed : Result::InstalledCleanupPending;
}

bool ProtectedFileReplacement::validateStaged(ValidateStage validate, void* context) {
  HalStorage::ExclusiveStorage storage;
  if (!active || !validate || !staged.close()) return false;
  Record record{};
  if (readRecord(record) != RecordStatus::Valid || record.phase != Phase::Preparing || !cardMatches(record))
    return false;
  const Paths paths(record);
  if (!validate(paths.stage, context)) return false;
  staged = Storage.open(paths.stage, O_WRONLY | O_AT_END);
  return static_cast<bool>(staged);
}

void ProtectedFileReplacement::abort() {
  HalStorage::ExclusiveStorage storage;
  if (!active) return;
  active = false;
  if (!staged.close()) return;
  Record record{};
  if (readRecord(record) == RecordStatus::Valid && record.phase == Phase::Preparing && cardMatches(record))
    cleanupAndClear(record);
}

ProtectedFileReplacement::RecoveryResult ProtectedFileReplacement::recover(Invalidate invalidate,
                                                                           CheckAbsent checkAbsent) {
  HalStorage::ExclusiveStorage storage;
  Record record{};
  const RecordStatus status = readRecord(record);
  if (status == RecordStatus::Missing) return RecoveryResult::NoPending;
  if (status != RecordStatus::Valid) return RecoveryResult::RecoveryRequired;
  if (!cardMatches(record)) {
    // In PREPARE the original was never modified. A lost or swapped card
    // must not make us remove any of its transaction files.
    if (record.phase == Phase::Preparing)
      return clearRecord() ? RecoveryResult::Recovered : RecoveryResult::RecoveryRequired;
    return RecoveryResult::RecoveryRequired;
  }
  if (record.phase == Phase::Preparing)
    return cleanupAndClear(record) ? RecoveryResult::Recovered : RecoveryResult::RecoveryRequired;
  if (!Storage.hasExactPathSpelling(record.destination, true)) return RecoveryResult::RecoveryRequired;
  const Paths paths(record);
  Digest current;
  const bool guarded = needsBookStateGuard(record);
  const bool existed = record.destinationExisted & DESTINATION_EXISTED;
  if (guarded && !existed && record.phase == Phase::Publishing) {
    // The guarded target may have appeared while power was off. Only a full
    // staged copy is ours; never remove or overwrite an uncertain partial file.
    const bool absent = checkAbsent && checkAbsent(record.destination);
    if (absent) {
      if (!bookStateDefinitelyAbsent(record.destination)) return RecoveryResult::RecoveryRequired;
    } else if (!readDigest(record.destination, current) || !same(current, record.stage) ||
               !identicalFiles(record.destination, paths.stage, record.stage.size) ||
               !bookStateDefinitelyAbsentExceptBook(record.destination)) {
      return RecoveryResult::RecoveryRequired;
    }
  }
  bool existingIsBackup = false;
  if (record.phase == Phase::Publishing && existed) {
    if (!readDigest(record.destination, current)) return RecoveryResult::RecoveryRequired;
    existingIsBackup =
        same(current, record.backup) && identicalFiles(record.destination, paths.backup, record.backup.size);
    if (!existingIsBackup &&
        (!same(current, record.stage) || !identicalFiles(record.destination, paths.stage, record.stage.size) ||
         (guarded && !bookStateDefinitelyAbsentExceptBook(record.destination))))
      return RecoveryResult::RecoveryRequired;
  }
  // When no book bytes need to change, leave any offline reading state intact.
  const bool retainState = guarded &&
                           (existingIsBackup || record.phase == Phase::Committed || record.phase == Phase::RolledBack);
  if (!retainState && (!invalidate || !invalidate(record.destination)))
    return RecoveryResult::RecoveryRequired;
  if (record.phase == Phase::Publishing) {
    if (!(record.destinationExisted & DESTINATION_EXISTED)) {
      // A different or partially written destination may contain external
      // changes. Retain both copies unless it matches the stage or the name
      // can be proven absent before exclusive creation.
      const bool matches = readDigest(record.destination, current) && same(current, record.stage);
      if (!matches) {
        if (!checkAbsent || !checkAbsent(record.destination)) return RecoveryResult::RecoveryRequired;
        bool created = false;
        if (!copyVerified(paths.stage, record.destination, true, record.stage, &created))
          return discardFailedNewPublication(record, created, checkAbsent) ? RecoveryResult::Recovered
                                                                           : RecoveryResult::RecoveryRequired;
      }
      record.phase = Phase::Committed;
      if (!writeRecord(record)) return RecoveryResult::RecoveryRequired;
      return cleanupAndClear(record) ? RecoveryResult::Recovered : RecoveryResult::RecoveryRequired;
    }
    // Leave an already-restored original alone. Restore a complete known
    // staged copy only; partial or externally changed files remain gated.
    if (!existingIsBackup && !copyVerified(paths.backup, record.destination, false, record.backup))
      return RecoveryResult::RecoveryRequired;
    record.phase = Phase::RolledBack;
    if (!writeRecord(record)) return RecoveryResult::RecoveryRequired;
  } else if (record.phase == Phase::RolledBack) {
    if (!(record.destinationExisted & DESTINATION_EXISTED)) {
      if (!checkAbsent || !checkAbsent(record.destination)) return RecoveryResult::RecoveryRequired;
    } else if (!readDigest(record.destination, current) || !same(current, record.backup)) {
      return RecoveryResult::RecoveryRequired;
    }
  } else if (!readDigest(record.destination, current) || !same(current, record.stage)) {
    // A committed upload must still match its staged contents. Keep all copies
    // for manual recovery if it cannot be verified.
    return RecoveryResult::RecoveryRequired;
  }
  return cleanupAndClear(record) ? RecoveryResult::Recovered : RecoveryResult::RecoveryRequired;
}

bool ProtectedFileReplacement::hasPending() {
  Record record{};
  return readRecord(record) != RecordStatus::Missing;
}

bool ProtectedFileReplacement::pendingInfo(std::string& destination, std::string& privateDirectory) {
  destination.clear();
  privateDirectory.clear();
  Record record{};
  if (readRecord(record) != RecordStatus::Valid) return false;
  const Paths paths(record);
  destination = record.destination;
  privateDirectory = paths.directory;
  return true;
}

// SD files remain untouched for manual recovery.
bool ProtectedFileReplacement::discardPendingRecord() {
  HalStorage::ExclusiveStorage storage;
  if (!clearRecord()) return false;
  Record record{};
  return readRecord(record) == RecordStatus::Missing;
}
