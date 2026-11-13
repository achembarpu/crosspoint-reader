#pragma once

#include <HalStorage.h>
#include <Logging.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace ProgressFile {

enum class ReadResult : uint8_t { Missing, Loaded, Invalid, IoError };
constexpr size_t EPUB_IMAGE_PROGRESS_SIZE = 27;
constexpr size_t EPUB_TEXT_PROGRESS_SIZE = 11;
constexpr uint8_t EPUB_TEXT_PROGRESS_MARKER = 0;
constexpr uint8_t EPUB_IMAGE_PROGRESS_MARKER = 1;
constexpr uint8_t EPUB_PAGE_PROGRESS_MARKER = 2;
struct ImagePosition {
  uint32_t sourceOffset;
  uint32_t occurrence;
  uint32_t chapterCrc;
  uint32_t chapterSize;
  bool operator==(const ImagePosition& other) const {
    return sourceOffset == other.sourceOffset && occurrence == other.occurrence && chapterCrc == other.chapterCrc &&
           chapterSize == other.chapterSize;
  }
  bool operator!=(const ImagePosition& other) const { return !(*this == other); }
};

// An open or short-read failure must not be mistaken for a fresh book: the
// next successful page render would otherwise overwrite the saved position.
template <size_t Capacity>
inline ReadResult read(const std::string& cachePath, uint8_t (&data)[Capacity], size_t& dataSize) {
  dataSize = 0;
  const std::string path = cachePath + "/progress.bin";
  HalStorage::ExclusiveStorage lock;
  // A surviving temporary file may contain a newer position, even when the
  // canonical file still exists. Leave both untouched until it is resolved.
  if (!Storage.isPathDefinitelyAbsent(path + ".tmp")) return ReadResult::IoError;
  HalFile file;
  if (!Storage.openFileForRead("PRG", path, file)) {
    return Storage.isPathDefinitelyAbsent(path) ? ReadResult::Missing : ReadResult::IoError;
  }
  const size_t size = file.size();
  // Unknown or truncated records must not be treated as fresh progress.
  if ((size != 4 && size != 6 && size != 10 && size != EPUB_TEXT_PROGRESS_SIZE && size != EPUB_IMAGE_PROGRESS_SIZE) ||
      size > Capacity)
    return ReadResult::IoError;
  const int bytesRead = file.read(data, size);
  if (bytesRead != static_cast<int>(size) || !file.close()) return ReadResult::IoError;
  if constexpr (Capacity >= EPUB_TEXT_PROGRESS_SIZE) {
    if (size == EPUB_TEXT_PROGRESS_SIZE && data[10] != EPUB_TEXT_PROGRESS_MARKER &&
        data[10] != EPUB_PAGE_PROGRESS_MARKER)
      return ReadResult::IoError;
  }
  if constexpr (Capacity >= EPUB_IMAGE_PROGRESS_SIZE) {
    if (size == EPUB_IMAGE_PROGRESS_SIZE && data[10] != EPUB_IMAGE_PROGRESS_MARKER) return ReadResult::IoError;
  }
  dataSize = size;
  return ReadResult::Loaded;
}

// Keep the exact pre-upgrade record before replacing it. The filename is
// content-addressed, but an existing file is always compared byte-for-byte.
inline bool preserve(const std::string& cachePath, const uint8_t* data, size_t size) {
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

// Write and close a new temp before replacing the canonical progress file.
// FAT remove + rename is not atomic. A surviving temp needs manual inspection;
// exclusive creation prevents retries from destroying it.
inline bool writeAtomic(const std::string& cachePath, const uint8_t* data, size_t len) {
  const std::string finalPath = cachePath + "/progress.bin";
  const std::string tmpPath = cachePath + "/progress.bin.tmp";

  {
    HalFile f = Storage.open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_EXCL);
    if (!f) {
      LOG_ERR("PRG", "Could not open temp progress file for write: %s", tmpPath.c_str());
      return false;
    }
    const size_t written = f.write(data, len);
    if (written != len) {
      LOG_ERR("PRG", "Short write saving progress to %s: %u/%u bytes", tmpPath.c_str(), (unsigned)written,
              (unsigned)len);
      return false;
    }
    if (!f.close()) {
      LOG_ERR("PRG", "Failed to close temp progress file: %s", tmpPath.c_str());
      return false;
    }
  }

  // SdFat's rename does not overwrite an existing destination. Keep the lock
  // across removal and publication; a failed removal is safe only if the file
  // was already absent, as on a first save.
  HalStorage::ExclusiveStorage lock;
  if (!Storage.remove(finalPath.c_str()) && !Storage.isPathDefinitelyAbsent(finalPath)) {
    LOG_ERR("PRG", "Could not remove old progress file: %s", finalPath.c_str());
    return false;
  }
  if (!Storage.rename(tmpPath.c_str(), finalPath.c_str())) {
    LOG_ERR("PRG", "Failed to rename temp progress into place: %s", finalPath.c_str());
    return false;
  }
  return true;
}

}  // namespace ProgressFile
