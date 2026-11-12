#pragma once

#include <HalStorage.h>
#include <Memory.h>

#include <string>

#include "ProtectedFileReplacement.h"
#include "TransferAdmission.h"
#include "util/BookCacheUtils.h"
#include "util/StoragePathUtils.h"
#include "util/TaskWatchdog.h"

// Owns the single durable replacement until it is installed or abandoned.
class SafeDownloadFile {
 public:
  ~SafeDownloadFile() { abort(); }

  bool begin(const std::string& path, bool requireAbsent = false,
             ProtectedFileReplacement::PrePublish prePublish = nullptr, const void* owner = nullptr) {
    if (prePublish && !requireAbsent) return false;
    if (admitted || !transferadmission::tryBegin(false, owner)) return false;
    admitted = true;
    HalStorage::ExclusiveStorage lock;
    HalFile existing = Storage.open(path.c_str());
    const bool exists = static_cast<bool>(existing);
    if ((exists && (existing.isDirectory() || !existing.close() || requireAbsent)) ||
        (!exists && !isPathDefinitelyAbsent(path))) {
      release();
      return false;
    }
    if (prePublish && !prePublish(path)) {
      release();
      return false;
    }
    const auto result = replacement.begin(path, exists, isPathDefinitelyAbsent);
    if (result != ProtectedFileReplacement::BeginResult::Ready) {
      if (result == ProtectedFileReplacement::BeginResult::RecoveryRequired) {
        transferadmission::setRecoveryRequired();
        admitted = false;
      } else {
        release();
      }
      return false;
    }
    active = true;
    checkBeforePublish = prePublish;
    return true;
  }

  HalFile& file() { return replacement.stagedFile(); }
  bool isActive() const { return active; }

  bool rewind() { return active && file().truncate(0) && file().seek(0); }
  bool validate(ProtectedFileReplacement::ValidateStage validate, void* context) {
    return active && replacement.validateStaged(validate, context);
  }

  // Publish an already downloaded file without renaming either FAT chain.
  static bool publishFile(const std::string& sourcePath, const std::string& destination) {
    HalStorage::ExclusiveStorage lock;
    HalFile source = Storage.open(sourcePath.c_str());
    if (!source || source.isDirectory() || !Storage.hasExactPathSpelling(sourcePath, false)) return false;
    HalFile existing = Storage.open(destination.c_str());
    if (existing) {
      const auto sourceCluster = source.firstCluster();
      const auto destinationCluster = existing.firstCluster();
      if (existing.isDirectory() || sourceCluster < 2 || destinationCluster < 2 ||
          sourceCluster == destinationCluster || !existing.close())
        return false;
    }
    SafeDownloadFile output;
    if (!output.begin(destination)) return false;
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

  bool finish(ProtectedFileReplacement::Progress progress = nullptr, void* progressContext = nullptr) {
    if (!active) return false;
    active = false;
    const auto result = replacement.finish(invalidateBookDerivedCache, isPathDefinitelyAbsent, progress,
                                           progressContext, checkBeforePublish);
    if (result == ProtectedFileReplacement::Result::Installed ||
        result == ProtectedFileReplacement::Result::NotInstalled) {
      release();
    } else {
      transferadmission::setRecoveryRequired();
      admitted = false;
    }
    return result == ProtectedFileReplacement::Result::Installed;
  }

  void abort() {
    if (!active) {
      release();
      return;
    }
    active = false;
    replacement.abort();
    if (ProtectedFileReplacement::recover(invalidateBookDerivedCache, isPathDefinitelyAbsent) ==
        ProtectedFileReplacement::RecoveryResult::RecoveryRequired) {
      transferadmission::setRecoveryRequired();
      admitted = false;
    } else {
      release();
    }
  }

 private:
  void release() {
    if (admitted) transferadmission::end();
    admitted = false;
  }
  ProtectedFileReplacement replacement;
  ProtectedFileReplacement::PrePublish checkBeforePublish = nullptr;
  bool admitted = false;
  bool active = false;
};
