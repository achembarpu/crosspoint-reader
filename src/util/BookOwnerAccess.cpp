#include "BookOwnerAccess.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <Memory.h>

#include <cstdio>
#include <functional>

#include "BookOwnerRegistry.h"
#include "BookmarkUtil.h"

namespace bookowneraccess {
bool mayUseLegacyState(const std::string& path) {
  [[maybe_unused]] HalStorage::ExclusiveStorage lock;
  const auto status = bookowner::status();
  // Existing cards retain their current behavior, including non-ASCII paths.
  if (status == bookowner::Result::NotInitialized) return true;
  if (status != bookowner::Result::Ok || !Storage.hasExactPathSpelling(path, false)) return false;

  const bool reflowable = FsHelpers::hasReflowableBookExtension(path);
  if (!reflowable && !FsHelpers::hasXtcExtension(path)) return false;
  auto binding = makeUniqueNoThrow<bookowner::Binding>();
  if (!binding || bookowner::lookup(path, *binding) != bookowner::Result::Missing) return false;

  const auto hash = std::to_string(std::hash<std::string>{}(path));
  const auto bookmark = BookmarkUtil::getBookmarkPath(path);
  if (bookmark.size() >= binding->bookmarkPath.size()) return false;
  std::snprintf(binding->cachePath.data(), binding->cachePath.size(), "/.crosspoint/%s_%s", reflowable ? "epub" : "xtc",
                hash.c_str());
  std::snprintf(binding->clippingPath.data(), binding->clippingPath.size(), "/.crosspoint/clippings/epub_%s.bin",
                hash.c_str());
  std::snprintf(binding->bookmarkPath.data(), binding->bookmarkPath.size(), "%s", bookmark.c_str());
  bookowner::OwnerId owner{};
  return bookowner::lookupReservation(*binding, owner) == bookowner::Result::Missing;
}
}  // namespace bookowneraccess
