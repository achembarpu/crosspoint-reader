#include "BookCacheUtils.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Xtc.h>
#include <strings.h>

#include <cstring>

#include "BookCacheDerived.h"
#include "ClippingStore.h"

namespace {
std::string getBookCachePath(const std::string& path) {
  if (FsHelpers::hasReflowableBookExtension(path)) {
    return Epub::findCachePath(path, "/.crosspoint");
  }
  if (FsHelpers::hasXtcExtension(path)) {
    return Xtc(path, "/.crosspoint").getCachePath();
  }
  return "";
}
}  // namespace

bool isBookCacheDirectoryName(const char* name) {
  if (!name) {
    return false;
  }

  constexpr char EPUB_PREFIX[] = "epub_";
  constexpr char TXT_PREFIX[] = "txt_";
  constexpr char XTC_PREFIX[] = "xtc_";

  return strncmp(name, EPUB_PREFIX, std::size(EPUB_PREFIX) - 1) == 0 ||
         strncmp(name, TXT_PREFIX, std::size(TXT_PREFIX) - 1) == 0 ||
         strncmp(name, XTC_PREFIX, std::size(XTC_PREFIX) - 1) == 0;
}

void clearBookCache(const std::string& path) {
  const std::string cachePath = getBookCachePath(path);
  if (cachePath.empty()) return;
  if (Storage.exists(cachePath.c_str()) && !Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("BookCache", "Failed to clear cache: %s", cachePath.c_str());
  }
  LOG_DBG("BookCache", "Done checking metadata cache for: %s", path.c_str());
}

void sleepImageChanged(const char* path) {
  while (path[0] == '/' && path[1] == '/') ++path;
  // FAT names are case-insensitive.
  if (strcasecmp(path, "/sleep.bmp") != 0 && strncasecmp(path, "/sleep/", 7) != 0 &&
      strncasecmp(path, "/.sleep/", 8) != 0) {
    return;
  }
  auto dir = Storage.open("/.crosspoint");
  if (!dir || !dir.isDirectory()) return;
  char cachePath[64] = "/.crosspoint/";
  constexpr size_t DIR_LEN = 13;
  char* const name = cachePath + DIR_LEN;
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    name[0] = '\0';
    entry.getName(name, sizeof(cachePath) - DIR_LEN);
    entry.close();
    // Only sleep_<key>.bmp: sleep_frame.bin must stay.
    const size_t len = strlen(name);
    if (len > 4 && strncmp(name, "sleep_", 6) == 0 && strcmp(name + len - 4, ".bmp") == 0) Storage.remove(cachePath);
  }
}

namespace {
struct CacheSearch {
  const char* name;
  bool found = false;
  bool directory = false;
};

bool findCacheRoot(const char* name, bool isDir, void* context) {
  auto& search = *static_cast<CacheSearch*>(context);
  if (!strcasecmp(name, search.name)) {
    if (search.found) return false;
    search.found = true;
    search.directory = isDir;
  }
  return true;
}

struct GeneratedDirectory {
  std::string path;
  bool sections;
};

struct DerivedRoot {
  const std::string& path;
};

bool removeGeneratedChild(const char* name, bool isDir, void* context) {
  auto& directory = *static_cast<GeneratedDirectory*>(context);
  // Old sections may be the only context for page-only progress, bookmarks or
  // clippings. Removing the CSS generation causes new layouts to rebuild while
  // preserving these bounded recovery files.
  if (directory.sections) return true;
  if (isDir) return true;  // Preserve unknown user directories.
  const char* p = name;
  if (!directory.sections && !strncasecmp(p, ".tmp_", 5)) p += 5;
  if (!book_cache_derived::digits(p)) return true;
  const bool generated = directory.sections
                             ? (!strcasecmp(p, ".bin") || !strcasecmp(p, ".alt.bin") || !strcasecmp(p, ".bin.part"))
                             : !strcasecmp(p, ".html");
  if (!generated) return true;
  return Storage.remove((directory.path + "/" + name).c_str());
}

// A CSS publication receipt or unowned legacy replacement may be the only
// recovery context. Do not remove any related cache until it is resolved.
bool noCssRecoveryArtifact(const char* name, bool, void*) {
  for (const char* suffix : {"css_rules.cache.tmp", "css_rules.cache.bak", "css_rules.cache.intent",
                             "css_rules.cache.stage", "css_rules.cache.previous"})
    if (!strcasecmp(name, suffix)) return false;
  return true;
}

bool removeDerived(const char* name, bool isDir, void* context) {
  const auto kind = book_cache_derived::classify(name, isDir);
  if (kind == book_cache_derived::Kind::Keep) return true;
  const std::string path = static_cast<DerivedRoot*>(context)->path + "/" + name;
  if (kind == book_cache_derived::Kind::File || kind == book_cache_derived::Kind::ImageFile)
    return Storage.remove(path.c_str());
  GeneratedDirectory directory{path, !strcasecmp(name, "sections")};
  return Storage.visitDirectoryChecked(path.c_str(), removeGeneratedChild, &directory);
}

bool removeImageCache(const char* name, bool isDir, void* context) {
  if (book_cache_derived::classify(name, isDir) != book_cache_derived::Kind::ImageFile) return true;
  const auto& root = static_cast<DerivedRoot*>(context)->path;
  return Storage.remove((root + "/" + name).c_str());
}

bool removeSleepImageScratch(const char* name, bool isDir, void*) {
  if (isDir || strncasecmp(name, "sleep_image_", 12)) return true;
  const char* suffix = name + 12;
  if (!book_cache_derived::digits(suffix) || *suffix++ != '_' || !book_cache_derived::digits(suffix) ||
      (strcasecmp(suffix, ".pxc") && strcasecmp(suffix, ".pxc.tmp")))
    return true;
  return Storage.remove((std::string("/.crosspoint/") + name).c_str());
}

bool removeSleepConvertedImage(const char* name, bool isDir, void*) {
  if (isDir || strncasecmp(name, "sleep_", 6)) return true;
  const char* suffix = name + 6;
  if (!book_cache_derived::digits(suffix) || (strcasecmp(suffix, ".bmp") && strcasecmp(suffix, ".bmp.tmp")))
    return true;
  return Storage.remove((std::string("/.crosspoint/") + name).c_str());
}

bool clearImageCacheEntry(const char* name, bool isDir, void*) {
  if (!isDir) {
    if (!strncasecmp(name, "sleep_image_", 12)) return removeSleepImageScratch(name, isDir, nullptr);
    return removeSleepConvertedImage(name, isDir, nullptr);
  }
  const char* suffix = nullptr;
  if (!strncasecmp(name, "epub_", 5)) suffix = name + 5;
  if (!strncasecmp(name, "xtc_", 4) || !strncasecmp(name, "txt_", 4)) suffix = name + 4;
  if (!suffix || !book_cache_derived::digits(suffix) || *suffix != '\0') return true;
  const std::string root = std::string("/.crosspoint/") + name;
  DerivedRoot context{root};
  return Storage.visitDirectoryChecked(root.c_str(), removeImageCache, &context);
}

bool invalidateCacheDirectory(const char* name, bool isDir, void*) {
  if (!isDir) return clearImageCacheEntry(name, false, nullptr);
  const char* suffix = nullptr;
  if (!strncasecmp(name, "epub_", 5)) suffix = name + 5;
  if (!strncasecmp(name, "xtc_", 4) || !strncasecmp(name, "txt_", 4)) suffix = name + 4;
  if (!suffix || !book_cache_derived::digits(suffix) || *suffix != '\0') return true;
  std::string root = std::string("/.crosspoint/") + name;
  if (!Storage.visitDirectoryChecked(root.c_str(), noCssRecoveryArtifact, nullptr)) return false;
  DerivedRoot context{root};
  return Storage.visitDirectoryChecked(root.c_str(), removeDerived, &context);
}
}  // namespace

bool invalidateSleepImageCache(const std::string& path) {
  const char* name = path.c_str();
  while (name[0] == '/' && name[1] == '/') ++name;
  if (strcasecmp(name, "/sleep.bmp") && strncasecmp(name, "/sleep/", 7) && strncasecmp(name, "/.sleep/", 8))
    return true;
  HalStorage::ExclusiveStorage lock;
  return Storage.visitDirectoryChecked("/.crosspoint", removeSleepConvertedImage, nullptr);
}

bool clearBookDerivedCache(const std::string& root) {
  constexpr char cachePrefix[] = "/.crosspoint/";
  if (root.compare(0, sizeof(cachePrefix) - 1, cachePrefix) != 0) return false;
  const char* name = root.c_str() + sizeof(cachePrefix) - 1;
  const char* suffix = nullptr;
  if (!strncmp(name, "epub_", 5)) suffix = name + 5;
  if (!strncmp(name, "xtc_", 4) || !strncmp(name, "txt_", 4)) suffix = name + 4;
  if (!suffix || !book_cache_derived::digits(suffix) || *suffix != '\0') return false;

  HalStorage::ExclusiveStorage lock;
  CacheSearch search{name};
  if (!Storage.visitDirectoryChecked("/.crosspoint", findCacheRoot, &search)) return false;
  if (!search.found) return true;
  if (!search.directory) return false;
  if (!Storage.visitDirectoryChecked(root.c_str(), noCssRecoveryArtifact, nullptr)) return false;
  DerivedRoot context{root};
  return Storage.visitDirectoryChecked(root.c_str(), removeDerived, &context);
}

bool invalidateBookDerivedCache(const std::string& path) {
  if (!invalidateSleepImageCache(path)) return false;
  std::string root;
  if (FsHelpers::hasReflowableBookExtension(path)) {
    auto book = makeUniqueNoThrow<Epub>(path, "/.crosspoint");
    if (!book) return false;
    root = book->getCachePath();
  } else if (FsHelpers::hasXtcExtension(path)) {
    auto book = makeUniqueNoThrow<Xtc>(path, "/.crosspoint");
    if (!book) return false;
    root = book->getCachePath();
  } else {
    return true;
  }

  return clearBookDerivedCache(root);
}

bool clearSleepImageScratch() {
  HalStorage::ExclusiveStorage lock;
  return Storage.visitDirectoryChecked("/.crosspoint", removeSleepImageScratch, nullptr);
}

bool clearAllImageCaches() {
  HalStorage::ExclusiveStorage lock;
  return Storage.visitDirectoryChecked("/.crosspoint", clearImageCacheEntry, nullptr);
}

bool invalidateAllBookDerivedCaches() {
  return Storage.visitDirectoryChecked("/.crosspoint", invalidateCacheDirectory, nullptr);
}

bool removeBookFile(const std::string& path) {
  if (!invalidateSleepImageCache(path)) return false;
  if (!Storage.remove(path.c_str())) return false;
  sleepImageChanged(path.c_str());
  if (!cachePath.empty() && Storage.exists(cachePath.c_str()) && !Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("BookCache", "Failed to clear cache after deleting book: %s", cachePath.c_str());
  }
  return ClippingStore::deleteForFilePath(path, "epub");
}
