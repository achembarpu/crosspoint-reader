#include "Txt.h"

#include <CheckedImageFile.h>
#include <Epub/BookMetadataCache.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>
#include <Utf8.h>

#include <cstring>
#include <optional>

#include "TxtToHtml.h"

bool Txt::isTxtOrMd(std::string_view path) {
  return FsHelpers::hasTxtExtension(path) || FsHelpers::hasMarkdownExtension(path);
}

std::string Txt::findCompanionCoverImage(const std::string& filepath) {
  std::string folder = FsHelpers::extractFolderPath(filepath);

  std::string baseName = FsHelpers::getFileNameWithoutExtension(filepath);
  const char* extensions[] = {".bmp", ".jpg", ".jpeg", ".png", ".BMP", ".JPG", ".JPEG", ".PNG"};

  for (const auto& ext : extensions) {
    std::string coverPath = folder + "/" + baseName + ext;
    if (Storage.exists(coverPath.c_str())) return coverPath;
  }

  const char* coverNames[] = {"cover", "Cover", "COVER"};
  for (const auto& name : coverNames) {
    for (const auto& ext : extensions) {
      std::string coverPath = folder + "/" + std::string(name) + ext;
      if (Storage.exists(coverPath.c_str())) return coverPath;
    }
  }

  return "";
}

namespace {
bool streamSource(const std::string& filepath, Print& out, MarkdownToHtml::Heading heading = nullptr,
                  void* context = nullptr) {
  const uint32_t t0 = millis();
  HalFile src;
  if (!Storage.openFileForRead("TXT", filepath, src)) {
    LOG_ERR("TXT", "Failed to open TXT/MD for streaming: %s", filepath.c_str());
    return false;
  }

  const size_t srcSize = src.size();
  LOG_DBG("TXT", "Converting TXT/MD to HTML: %s (%zu bytes)", filepath.c_str(), srcSize);

  const bool ok = TxtToHtml::stream(
      filepath, &src, [](void* ctx, uint8_t* buf, size_t size) { return static_cast<HalFile*>(ctx)->read(buf, size); },
      out, heading, context);

  LOG_DBG("TXT", "Converted TXT/MD to HTML in %lu ms (%zu bytes in)", millis() - t0, srcSize);
  return src.close() && ok;
}
}  // namespace

bool Txt::streamTxtToHtml(const std::string& filepath, Print& out) { return streamSource(filepath, out); }

bool Txt::buildTxtCache(const std::string& filepath, const std::string& cachePath,
                        std::unique_ptr<BookMetadataCache>& bookMetadataCache) {
  LOG_DBG("TXT", "Building metadata cache for TXT: %s", filepath.c_str());

  HalFile source;
  if (!Storage.openFileForRead("TXT", filepath, source)) {
    LOG_ERR("TXT", "Cannot open source; preserving existing cache: %s", filepath.c_str());
    return false;
  }
  if (!source.close()) return false;

  if (!Storage.exists(cachePath.c_str())) {
    Storage.mkdir(cachePath.c_str());
  } else {
    invalidateCache(cachePath);
  }

  if (!bookMetadataCache->beginWrite()) {
    LOG_ERR("TXT", "Could not begin writing cache");
    return false;
  }

  if (!bookMetadataCache->beginContentOpfPass()) {
    LOG_ERR("TXT", "Could not begin writing content.opf pass");
    return false;
  }

  bookMetadataCache->createSpineEntry("content.html");

  if (!bookMetadataCache->endContentOpfPass()) {
    LOG_ERR("TXT", "Could not end writing content.opf pass");
    return false;
  }

  if (!bookMetadataCache->beginTocPass()) {
    LOG_ERR("TXT", "Could not begin writing toc pass");
    return false;
  }

  const std::string title = FsHelpers::getFileNameWithoutExtension(filepath);
  std::optional<CheckedImageFile> markdown;
  if (FsHelpers::hasMarkdownExtension(filepath)) {
    const auto htmlDir = cachePath + "/html";
    if (!Storage.ensureDirectoryExists(htmlDir.c_str())) return false;
    markdown.emplace("MD", htmlDir + "/0.html");
    const auto heading = [](void* context, const std::string& title, const char* anchor, uint8_t level) {
      static_cast<BookMetadataCache*>(context)->createTocEntry(title, "content.html", anchor, level);
    };
    if (!markdown->open() || !streamSource(filepath, *markdown, heading, bookMetadataCache.get()) || !markdown->close())
      return false;
  }
  if (bookMetadataCache->getTocCount() == 0) bookMetadataCache->createTocEntry(title, "content.html", "", 0);

  if (!bookMetadataCache->endTocPass()) {
    LOG_ERR("TXT", "Could not end writing toc pass");
    return false;
  }

  if (!bookMetadataCache->endWrite()) {
    LOG_ERR("TXT", "Could not end writing cache");
    return false;
  }

  BookMetadataCache::BookMetadata bookMetadata;
  bookMetadata.title = utf8ComposeNfc(title);
  bookMetadata.language = "en";

  std::string companionCover = findCompanionCoverImage(filepath);
  if (!companionCover.empty()) {
    bookMetadata.coverItemHref = companionCover;
  }

  if (!bookMetadataCache->buildBookBin(filepath, bookMetadata)) {
    LOG_ERR("TXT", "Could not build book.bin for TXT");
    return false;
  }
  if (markdown && !markdown->publish()) return false;

  bookMetadataCache->cleanupTmpFiles();

  bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (!bookMetadataCache || bookMetadataCache->load() != BookMetadataCache::LoadResult::Loaded) {
    LOG_ERR("TXT", "Failed to reload cache after build");
    return false;
  }

  return true;
}
