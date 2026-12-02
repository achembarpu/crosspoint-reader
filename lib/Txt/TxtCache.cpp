#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstring>

#include "Txt.h"
#include "TxtToHtml.h"

void Txt::invalidateCache(const std::string& cachePath) {
  Storage.removeDir((cachePath + "/html").c_str());
  // Legacy page-number progress and bookmarks may still require old section
  // files. New sections carry a generation and are rebuilt on demand.
}

Txt::CacheStatus Txt::validateCache(const std::string& filepath, const std::string& cachePath, size_t cachedSize) {
  const std::string htmlPath = cachePath + "/html/0.html";
  HalFile htmlFile;
  bool htmlInvalid = false;
  if (Storage.openFileForRead("TXT", htmlPath, htmlFile)) {
    char header[80] = {};
    const size_t expected = std::min(htmlFile.size(), sizeof(header) - 1);
    if (expected == 0 || static_cast<int64_t>(htmlFile.read(header, expected)) != static_cast<int64_t>(expected))
      return CacheStatus::Unavailable;
    if (strstr(header, TxtToHtml::cacheVersionTag(filepath)) == nullptr) {
      LOG_DBG("TXT", "HTML cache version mismatch or missing: %s", htmlPath.c_str());
      htmlInvalid = true;
    }
    if (!htmlFile.close()) return CacheStatus::Unavailable;
  } else if (!Storage.isPathDefinitelyAbsent(htmlPath) && !Storage.isPathDefinitelyAbsent(cachePath + "/html")) {
    return CacheStatus::Unavailable;
  } else if (FsHelpers::hasMarkdownExtension(filepath)) {
    // The formatted chapter and its heading table are built in one pass.
    // A missing chapter also covers an interrupted metadata publication.
    htmlInvalid = true;
  }

  if (cachedSize > 0 || htmlInvalid) {
    HalFile rawFile;
    if (!Storage.openFileForRead("TXT", filepath, rawFile)) return CacheStatus::Unavailable;
    const size_t rawSize = rawFile.size();
    if (rawSize == 0 && cachedSize > 0) {
      uint8_t byte = 0;
      // A failed size query can also return zero in the simulator. Confirm
      // EOF after a successful seek before treating the source as empty.
      if (!rawFile.seek(0) || rawFile.read(&byte, 1) != 0) return CacheStatus::Unavailable;
    }
    if (!rawFile.close()) return CacheStatus::Unavailable;
    if (cachedSize > 0 && rawSize != cachedSize) {
      LOG_DBG("TXT", "File size changed (%u vs cached %u)", static_cast<uint32_t>(rawSize),
              static_cast<uint32_t>(cachedSize));
      return CacheStatus::Invalid;
    }
  }
  return htmlInvalid ? CacheStatus::Invalid : CacheStatus::Valid;
}
