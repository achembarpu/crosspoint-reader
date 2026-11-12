#pragma once

#include <HalStorage.h>
#include <Memory.h>

#include <cstring>
#include <string>

#include "SafeDownloadFile.h"
#include "TransferAdmission.h"
#include "util/PluginLocations.h"
#include "util/StoragePathUtils.h"
#include "util/TaskWatchdog.h"

// A fresh plugin remains undiscoverable until every staged member has been
// installed. Interrupted attempts retain their marker for manual recovery.
class PluginBundleInstall {
 public:
  PluginBundleInstall() = default;
  PluginBundleInstall(const PluginBundleInstall&) = delete;
  PluginBundleInstall& operator=(const PluginBundleInstall&) = delete;
  ~PluginBundleInstall() { transferadmission::releaseReservation(this); }

  // A new folder in an earlier root can shadow a same-named plugin, even
  // before it contains a manifest. Check all roots while storage is locked.
  static bool destinationAvailable(const std::string& dir) {
    HalStorage::ExclusiveStorage lock;
    const size_t slash = dir.rfind('/');
    if (slash == std::string::npos || slash + 1 == dir.size() || !PluginLocations::isPluginRoot(dir.substr(0, slash)))
      return false;
    const std::string name = dir.substr(slash + 1);
    for (const char* root : PluginLocations::ROOTS) {
      HalFile folder = Storage.open(root);
      if (!folder) {
        if (!isPathDefinitelyAbsent(root)) return false;
        continue;
      }
      if (!folder.isDirectory() || !folder.close() || !isPathDefinitelyAbsent(std::string(root) + "/" + name))
        return false;
    }
    return true;
  }

  bool begin(const std::string& dir) {
    if (!transferadmission::tryReserve(this)) return false;
    HalStorage::ExclusiveStorage lock;
    if (!destinationAvailable(dir) || !Storage.mkdir(dir.c_str())) return false;
    directory = dir;
    marker = dir + "/.installing";
    static constexpr char contents[] = "installing";
    SafeDownloadFile output;
    if (!output.begin(marker, true, nullptr, this) ||
        output.file().write(reinterpret_cast<const uint8_t*>(contents), sizeof(contents) - 1) != sizeof(contents) - 1 ||
        !output.finish())
      return false;
    markerCreated = true;
    return true;
  }

  bool publish(const std::string& sourcePath, const std::string& destination) {
    if (!markerCreated || destination.size() <= directory.size() ||
        destination.compare(0, directory.size(), directory) != 0 || destination[directory.size()] != '/')
      return false;
    bool markerAlias = false;
    if (!Storage.compareFatPaths(destination, marker.c_str(), markerAlias) || markerAlias) return false;
    HalStorage::ExclusiveStorage lock;
    const std::string parent = destination.substr(0, destination.rfind('/'));
    if (parent != directory && !Storage.exists(parent.c_str()) && !Storage.mkdir(parent.c_str())) return false;
    HalFile source = Storage.open(sourcePath.c_str());
    if (!source || source.isDirectory() || !Storage.hasExactPathSpelling(sourcePath, false)) return false;
    SafeDownloadFile output;
    if (!output.begin(destination, true, nullptr, this)) return false;
    auto buffer = makeUniqueNoThrow<uint8_t[]>(4096);
    if (!buffer) return false;
    uint64_t remaining = source.fileSize64();
    TaskWatchdogYield watchdog;
    while (remaining) {
      watchdog.tick();
      const size_t count = remaining < 4096 ? static_cast<size_t>(remaining) : 4096;
      const int n = source.read(buffer.get(), count);
      if (n <= 0 || static_cast<size_t>(n) > count || output.file().write(buffer.get(), n) != static_cast<size_t>(n))
        return false;
      remaining -= static_cast<size_t>(n);
    }
    if (!source.close()) return false;
    buffer.reset();
    return output.finish();
  }

  bool finish() {
    if (!markerCreated) return false;
    HalStorage::ExclusiveStorage lock;
    HalFile file = Storage.open(marker.c_str());
    char contents[10];
    if (!file || file.isDirectory() || file.fileSize64() != sizeof(contents) ||
        file.read(contents, sizeof(contents)) != sizeof(contents) || !file.close() ||
        memcmp(contents, "installing", sizeof(contents)) != 0 || !Storage.hasExactPathSpelling(marker, false))
      return false;
    if (!Storage.remove(marker.c_str())) return false;
    markerCreated = false;
    return true;
  }

 private:
  std::string directory;
  std::string marker;
  bool markerCreated = false;
};
