#include "ImageCacheMaintenance.h"

#include <CheckedImageFile.h>
#include <HalStorage.h>
#include <Logging.h>

#include <cstring>

#include "BookCacheUtils.h"

namespace {
constexpr char CACHE_ROOT[] = "/.crosspoint";
constexpr char MARKER_PATH[] = "/.crosspoint/.image-cache-v3";
constexpr char MARKER_CONTENT[] = "crosspoint-image-cache-v3";
}  // namespace

bool ensureImageCacheRevision() {
  if (!Storage.exists(CACHE_ROOT) && !Storage.mkdir(CACHE_ROOT)) return false;

  HalFile marker;
  if (Storage.openFileForRead("IMG", MARKER_PATH, marker)) {
    char contents[sizeof(MARKER_CONTENT) - 1];
    const bool valid = marker.size() == sizeof(contents) &&
                       marker.read(contents, sizeof(contents)) == sizeof(contents) &&
                       std::memcmp(contents, MARKER_CONTENT, sizeof(contents)) == 0;
    return marker.close() && valid;
  }
  if (!Storage.isPathDefinitelyAbsent(MARKER_PATH)) return false;
  if (!clearAllImageCaches()) return false;

  CheckedImageFile output("IMG", MARKER_PATH);
  if (!output.open()) return false;
  return output.writeAll(reinterpret_cast<const uint8_t*>(MARKER_CONTENT), sizeof(MARKER_CONTENT) - 1) &&
         output.publish();
}
