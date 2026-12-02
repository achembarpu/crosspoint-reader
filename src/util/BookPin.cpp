#include "BookPin.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Xtc.h>

namespace {
constexpr char PIN_MARKER[] = "/pinned";

std::string cachePathForBook(const std::string& path) {
  if (FsHelpers::hasReflowableBookExtension(path)) return Epub::cachePathFor(path, "/.crosspoint");
  if (FsHelpers::hasXtcExtension(path)) return Xtc::cachePathFor(path, "/.crosspoint");
  return {};
}
}  // namespace

bool isBookPinned(const std::string& path) {
  const auto root = cachePathForBook(path);
  return !root.empty() && Storage.exists((root + PIN_MARKER).c_str());
}

bool setBookPinned(const std::string& path, const bool pinned) {
  const auto root = cachePathForBook(path);
  if (root.empty()) return false;

  HalStorage::ExclusiveStorage lock;
  const auto marker = root + PIN_MARKER;
  if (!pinned) {
    if (!Storage.remove(marker.c_str())) return false;
    Storage.rmdir(root.c_str());  // The root can be empty if the book has never been opened.
    return true;
  }
  if (!Storage.exists(path.c_str()) || !Storage.ensureDirectoryExists(root.c_str())) return false;
  auto file = Storage.open(marker.c_str(), O_WRONLY | O_CREAT | O_EXCL);
  if (!file) return false;
  const bool synced = file.sync();
  if (file.close() && synced) return true;
  Storage.remove(marker.c_str());
  return false;
}
