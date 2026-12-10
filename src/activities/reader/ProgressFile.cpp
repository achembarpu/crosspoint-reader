#include "ProgressFile.h"

#include <HalStorage.h>
#include <Logging.h>
#include <esp_rom_crc.h>

#include <array>
#include <cstring>
#include <span>

namespace ProgressFile {
namespace {

constexpr const char* slotNames[] = {"progress.0", "progress.1"};
constexpr const char* legacyName = "progress.bin";
constexpr char legacyTempName[] = "progress.bin.tmp";
constexpr uint8_t magic[] = {'P', 'R', 'G', '1'};
constexpr size_t sequenceOffset = 4;
constexpr size_t lengthOffset = 8;
constexpr size_t formatOffset = 9;
constexpr size_t payloadOffset = 10;
constexpr size_t checksumOffset = 20;
using Record = std::array<uint8_t, 24>;

enum class FileStatus { Missing, Valid, Incomplete, Unavailable };

struct Slot {
  FileStatus status = FileStatus::Missing;
  uint32_t sequence = 0;
  Position position;
};

bool supportsSize(Format format, size_t size) {
  return size == 4 || (format == Format::Reflowable && (size == 6 || size == 10));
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

FileStatus readSlot(const char* path, Format format, Slot& slot) {
  auto file = Storage.open(path);
  if (!file) return FileStatus::Missing;
  if (file.isDirectory() || file.size() > Record{}.size()) return FileStatus::Unavailable;
  if (file.size() < Record{}.size()) return FileStatus::Incomplete;

  Record record;
  const int n = file.read(record.data(), record.size());
  if (!file.close() || n != static_cast<int>(record.size())) return FileStatus::Unavailable;
  if (checksum(record) != readLe32(record.data() + checksumOffset)) return FileStatus::Incomplete;
  const size_t size = record[lengthOffset];
  if (std::memcmp(record.data(), magic, sizeof(magic)) != 0 || record[formatOffset] != static_cast<uint8_t>(format) ||
      !supportsSize(format, size))
    return FileStatus::Unavailable;

  slot.sequence = readLe32(record.data() + sequenceOffset);
  slot.position.size = size;
  std::memcpy(slot.position.bytes, record.data() + payloadOffset, size);
  return FileStatus::Valid;
}

FileStatus readLegacy(const char* path, Format format, Position& position) {
  auto file = Storage.open(path);
  if (!file) return FileStatus::Missing;
  const size_t size = file.size();
  if (file.isDirectory() || !supportsSize(format, size)) return FileStatus::Unavailable;
  const int n = file.read(position.bytes, size);
  if (!file.close() || n != static_cast<int>(size)) return FileStatus::Unavailable;
  position.size = size;
  return FileStatus::Valid;
}

ReadResult inspect(const std::string& cachePath, std::string& path, Format format, Slot (&slots)[2], int& newest,
                   Position& legacy) {
  const size_t base = path.size();
  const char* missing[4];
  size_t count = 0;
  for (int i = 0; i < 2; ++i) {
    auto& slot = slots[i];
    slot.status = readSlot(setLeaf(path, base, slotNames[i]), format, slot);
    if (slot.status == FileStatus::Unavailable) return ReadResult::Unavailable;
    if (slot.status == FileStatus::Missing) missing[count++] = slotNames[i];
    if (slot.status != FileStatus::Valid) continue;

    // Successful saves always alternate, so two intact records are adjacent,
    // including the wrap from UINT32_MAX to zero.
    if (newest == -1 || slot.sequence - slots[newest].sequence == 1) {
      newest = i;
    } else if (slots[newest].sequence - slot.sequence != 1) {
      return ReadResult::Unavailable;
    }
  }

  FileStatus legacyStatus = FileStatus::Missing;
  if (newest == -1) {
    legacyStatus = readLegacy(setLeaf(path, base, legacyName), format, legacy);
    if (legacyStatus == FileStatus::Unavailable) return ReadResult::Unavailable;
    if (legacyStatus == FileStatus::Missing) {
      // A legacy temp carries no checksum or expected record length. Preserve
      // an orphan for manual recovery, even if its current size looks valid.
      missing[count++] = legacyName;
      missing[count++] = legacyTempName;
      if (slots[0].status == FileStatus::Incomplete && slots[1].status == FileStatus::Incomplete)
        return ReadResult::Unavailable;
    }
  }
  if (count > 0 && !Storage.bookCacheFilesAbsent(cachePath.c_str(), std::span(missing, count)))
    return ReadResult::Unavailable;

  return newest >= 0 || legacyStatus == FileStatus::Valid ? ReadResult::Loaded : ReadResult::Missing;
}

}  // namespace

ReadResult read(const std::string& cachePath, Format format, Position& position) {
  auto path = pathBuffer(cachePath);
  HalStorage::StorageLock lock;
  Slot slots[2];
  Position legacy;
  int newest = -1;
  const auto result = inspect(cachePath, path, format, slots, newest, legacy);
  if (result == ReadResult::Loaded) {
    position = newest >= 0 ? slots[newest].position : legacy;
  } else {
    position = {};
  }
  return result;
}

bool save(const std::string& cachePath, Format format, const uint8_t* data, size_t size) {
  if (!supportsSize(format, size)) return false;
  auto path = pathBuffer(cachePath);
  const size_t base = path.size();
  HalStorage::StorageLock lock;
  Slot slots[2];
  Position legacy;
  int newest = -1;
  if (inspect(cachePath, path, format, slots, newest, legacy) == ReadResult::Unavailable) {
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
  record[formatOffset] = static_cast<uint8_t>(format);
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
