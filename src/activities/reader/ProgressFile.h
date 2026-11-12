#pragma once

#include <HalStorage.h>
#include <Logging.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace ProgressFile {

enum class ReadResult : uint8_t { Missing, Loaded, Invalid, IoError };

// An open or short-read failure must not be mistaken for a fresh book: the
// next successful page render would otherwise overwrite the saved position.
inline ReadResult read(const std::string& cachePath, uint8_t (&data)[10], size_t& dataSize) {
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
  // Zero can mean size lookup failure. Larger files are not a supported format.
  if (size == 0 || size > sizeof(data)) return ReadResult::IoError;
  const int bytesRead = file.read(data, size);
  if (bytesRead != static_cast<int>(size) || !file.close()) return ReadResult::IoError;
  dataSize = size;
  return size == 4 || size == 6 || size == 10 ? ReadResult::Loaded : ReadResult::Invalid;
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
