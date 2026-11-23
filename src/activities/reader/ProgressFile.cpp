#include "ProgressFile.h"

#include <HalStorage.h>
#include <Logging.h>
#include <esp_rom_crc.h>

#include <array>
#include <cstring>

namespace ProgressFile {
namespace {

constexpr const char* slotNames[] = {"progress.0", "progress.1"};
constexpr const char* legacyName = "progress.bin";
constexpr char legacyTempName[] = "progress.bin.tmp";
constexpr uint8_t magic[] = {'P', 'R', 'G', '2'};
constexpr size_t sequenceOffset = 4;
constexpr size_t lengthOffset = 8;
constexpr size_t payloadOffset = 9;
constexpr size_t checksumOffset = payloadOffset + EPUB_IMAGE_PROGRESS_SIZE;
using Record = std::array<uint8_t, checksumOffset + 4>;

struct Position {
  uint8_t bytes[EPUB_IMAGE_PROGRESS_SIZE]{};
  size_t size = 0;
};

enum class FileStatus { Missing, Valid, Incomplete, Unavailable };

struct Slot {
  FileStatus status = FileStatus::Missing;
  uint32_t sequence = 0;
  Position position;
};

bool validPosition(const uint8_t* data, size_t size, size_t capacity) {
  if (size > capacity) return false;
  switch (size) {
    case 4:
    case 6:
    case 10:
      return true;
    case EPUB_TEXT_PROGRESS_SIZE:
      return data[10] == EPUB_TEXT_PROGRESS_MARKER || data[10] == EPUB_PAGE_PROGRESS_MARKER;
    case EPUB_IMAGE_PROGRESS_SIZE:
      return data[10] == EPUB_IMAGE_PROGRESS_MARKER;
    default:
      return false;
  }
}

uint32_t readLe32(const uint8_t* bytes) {
  return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
         (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}

void writeLe32(uint8_t* bytes, uint32_t value) {
  for (size_t i = 0; i < sizeof(value); ++i) {
    bytes[i] = static_cast<uint8_t>(value);
    value >>= 8;
  }
}

uint32_t checksum(const Record& record) { return esp_rom_crc32_le(0, record.data(), checksumOffset); }

std::string pathBuffer(const std::string& cachePath) {
  std::string path;
  path.reserve(cachePath.size() + sizeof(legacyTempName));
  path.append(cachePath).push_back('/');
  return path;
}

// Reuse the path's storage for successive opens. Reserve for the longest name.
const char* setLeaf(std::string& path, size_t baseSize, const char* leaf) {
  path.resize(baseSize);
  path += leaf;
  return path.c_str();
}

FileStatus readSlot(const char* path, size_t capacity, Slot& slot) {
  auto file = Storage.open(path);
  if (!file) return Storage.isPathDefinitelyAbsent(path) ? FileStatus::Missing : FileStatus::Unavailable;
  if (file.isDirectory() || file.size() > Record{}.size()) return FileStatus::Unavailable;
  if (file.size() < Record{}.size()) return FileStatus::Incomplete;

  Record record;
  const int n = file.read(record.data(), record.size());
  if (!file.close() || n != static_cast<int>(record.size())) return FileStatus::Unavailable;
  if (checksum(record) != readLe32(record.data() + checksumOffset)) return FileStatus::Incomplete;
  const size_t size = record[lengthOffset];
  if (std::memcmp(record.data(), magic, sizeof(magic)) != 0 ||
      !validPosition(record.data() + payloadOffset, size, capacity)) return FileStatus::Unavailable;

  slot.sequence = readLe32(record.data() + sequenceOffset);
  slot.position.size = size;
  std::memcpy(slot.position.bytes, record.data() + payloadOffset, size);
  return FileStatus::Valid;
}

FileStatus readLegacy(const char* path, size_t capacity, Position& position) {
  auto file = Storage.open(path);
  if (!file) return Storage.isPathDefinitelyAbsent(path) ? FileStatus::Missing : FileStatus::Unavailable;
  const size_t size = file.size();
  if (file.isDirectory() || size > capacity || size > sizeof(position.bytes)) return FileStatus::Unavailable;
  const int n = file.read(position.bytes, size);
  if (!file.close() || n != static_cast<int>(size) || !validPosition(position.bytes, size, capacity))
    return FileStatus::Unavailable;
  position.size = size;
  return FileStatus::Valid;
}

ReadResult inspect(std::string& path, size_t capacity, Slot (&slots)[2], int& newest,
                   Position& legacy) {
  const size_t base = path.size();
  for (int i = 0; i < 2; ++i) {
    auto& slot = slots[i];
    slot.status = readSlot(setLeaf(path, base, slotNames[i]), capacity, slot);
    if (slot.status == FileStatus::Unavailable) return ReadResult::IoError;
    if (slot.status != FileStatus::Valid) continue;

    // Successful saves always alternate, so two intact records are adjacent,
    // including the wrap from UINT32_MAX to zero.
    if (newest == -1 || slot.sequence - slots[newest].sequence == 1) {
      newest = i;
    } else if (slots[newest].sequence - slot.sequence != 1) {
      return ReadResult::IoError;
    }
  }

  FileStatus legacyStatus = FileStatus::Missing;
  if (newest == -1) {
    // A v1 temporary save has no integrity marker. Preserve both raw files
    // for inspection when the earlier writer could not publish its save.
    if (!Storage.isPathDefinitelyAbsent(setLeaf(path, base, legacyTempName))) return ReadResult::IoError;
    legacyStatus = readLegacy(setLeaf(path, base, legacyName), capacity, legacy);
    if (legacyStatus == FileStatus::Unavailable) return ReadResult::IoError;
    if (legacyStatus == FileStatus::Missing && slots[0].status == FileStatus::Incomplete &&
        slots[1].status == FileStatus::Incomplete)
      return ReadResult::IoError;
  }

  return newest >= 0 || legacyStatus == FileStatus::Valid ? ReadResult::Loaded : ReadResult::Missing;
}

}  // namespace

ReadResult read(const std::string& cachePath, uint8_t* data, size_t capacity, size_t& dataSize) {
  auto path = pathBuffer(cachePath);
  HalStorage::ExclusiveStorage lock;
  Slot slots[2];
  Position legacy;
  int newest = -1;
  const auto result = inspect(path, capacity, slots, newest, legacy);
  dataSize = 0;
  if (result == ReadResult::Loaded) {
    const auto& position = newest >= 0 ? slots[newest].position : legacy;
    dataSize = position.size;
    std::memcpy(data, position.bytes, dataSize);
  }
  return result;
}

// Keep the exact pre-upgrade record before replacing it. The filename is
// content-addressed, but an existing file is always compared byte-for-byte.
bool preserve(const std::string& cachePath, const uint8_t* data, size_t size) {
  if (size != 4 && size != 6 && size != 10 && size != EPUB_TEXT_PROGRESS_SIZE && size != EPUB_IMAGE_PROGRESS_SIZE)
    return false;
  uint64_t hash = 14695981039346656037ull;
  for (size_t i = 0; i < size; ++i) hash = (hash ^ data[i]) * 1099511628211ull;
  const std::string path = cachePath + "/progress.legacy." + std::to_string(hash);
  HalStorage::ExclusiveStorage lock;
  const auto matches = [&]() {
    HalFile f;
    if (!Storage.openFileForRead("PRG", path, f)) return false;
    uint8_t existing[EPUB_IMAGE_PROGRESS_SIZE];
    const bool same =
        f.size() == size && f.read(existing, size) == static_cast<int>(size) && std::memcmp(existing, data, size) == 0;
    return f.close() && same;
  };
  if (!Storage.isPathDefinitelyAbsent(path)) return matches();
  HalFile f = Storage.open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL);
  if (!f) return false;
  const bool written = f.write(data, size) == size;
  const bool closed = f.close();
  if (written && closed && matches()) return true;
  // This file was exclusively created here and the canonical record is still
  // untouched. Remove our incomplete copy so a later save can retry.
  Storage.remove(path.c_str());
  return false;
}

bool save(const std::string& cachePath, const uint8_t* data, size_t size) {
  constexpr size_t capacity = EPUB_IMAGE_PROGRESS_SIZE;
  if (!validPosition(data, size, capacity)) return false;
  auto path = pathBuffer(cachePath);
  const size_t base = path.size();
  HalStorage::ExclusiveStorage lock;
  Slot slots[2];
  Position legacy;
  int newest = -1;
  if (inspect(path, capacity, slots, newest, legacy) == ReadResult::IoError) {
    LOG_ERR("PRG", "Could not safely read the previous position");
    return false;
  }

  const Position& previous = newest >= 0 ? slots[newest].position : legacy;
  if (size == previous.size && std::memcmp(data, previous.bytes, size) == 0) return true;

  // Keep the newest valid slot openable until this write has closed. Direct
  // writes to the other fixed-size file avoid FAT remove/rename and reuse its
  // allocation once both files have been created.
  const int target = newest < 0 ? 0 : 1 - newest;
  const auto flags = slots[target].status == FileStatus::Missing ? O_RDWR | O_CREAT | O_EXCL : O_RDWR;
  auto file = Storage.open(setLeaf(path, base, slotNames[target]), flags);
  if (!file) return false;

  Record record{};
  std::memcpy(record.data(), magic, sizeof(magic));
  writeLe32(record.data() + sequenceOffset, newest >= 0 ? slots[newest].sequence + 1 : 0);
  record[lengthOffset] = static_cast<uint8_t>(size);
  std::memcpy(record.data() + payloadOffset, data, size);
  writeLe32(record.data() + checksumOffset, checksum(record));
  const size_t written = file.write(record.data(), record.size());
  const bool closed = file.close();
  if (written != record.size() || !closed) {
    LOG_ERR("PRG", "Could not write or close the new position");
    return false;
  }
  return true;
}

}  // namespace ProgressFile
