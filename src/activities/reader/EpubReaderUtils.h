#pragma once

#include <Epub.h>
#include <Epub/PageLink.h>
#include <Logging.h>

#include <optional>
#include <vector>

#include "ProgressFile.h"

namespace EpubReaderUtils {

// Persists reader progress for an EPUB to its cache directory. Returns true on success.
inline bool saveProgress(const Epub& epub, int spineIndex, int pageNumber, int pageCount,
                         std::optional<uint32_t> visibleTextOffset = std::nullopt,
                         std::optional<ProgressFile::ImagePosition> imagePosition = std::nullopt,
                         bool unanchoredImage = false) {
  if (spineIndex < 0 || spineIndex > 0xFFFF || pageNumber < 0 || pageNumber > 0xFFFF || pageCount < 0 ||
      pageCount > 0xFFFF) {
    LOG_ERR("ERS", "Progress values out of range: spine=%d page=%d count=%d", spineIndex, pageNumber, pageCount);
    return false;
  }
  if ((imagePosition.has_value() || unanchoredImage) && !visibleTextOffset.has_value()) {
    LOG_ERR("ERS", "Image progress requires a visible text offset");
    return false;
  }
  uint8_t data[ProgressFile::EPUB_IMAGE_PROGRESS_SIZE];
  data[0] = spineIndex & 0xFF;
  data[1] = (spineIndex >> 8) & 0xFF;
  data[2] = pageNumber & 0xFF;
  data[3] = (pageNumber >> 8) & 0xFF;
  data[4] = pageCount & 0xFF;
  data[5] = (pageCount >> 8) & 0xFF;
  data[6] = data[7] = data[8] = data[9] = 0;
  data[10] = ProgressFile::EPUB_PAGE_PROGRESS_MARKER;
  size_t dataSize = ProgressFile::EPUB_TEXT_PROGRESS_SIZE;
  if (visibleTextOffset.has_value()) {
    data[6] = *visibleTextOffset & 0xFF;
    data[7] = (*visibleTextOffset >> 8) & 0xFF;
    data[8] = (*visibleTextOffset >> 16) & 0xFF;
    data[9] = (*visibleTextOffset >> 24) & 0xFF;
    data[10] = ProgressFile::EPUB_TEXT_PROGRESS_MARKER;
    dataSize = unanchoredImage ? 10 : ProgressFile::EPUB_TEXT_PROGRESS_SIZE;
  }
  if (imagePosition.has_value()) {
    data[10] = ProgressFile::EPUB_IMAGE_PROGRESS_MARKER;
    const auto write32 = [&data](size_t index, uint32_t value) {
      for (unsigned i = 0; i < 4; ++i) data[index + i] = (value >> (8 * i)) & 0xff;
    };
    write32(11, imagePosition->sourceOffset);
    write32(15, imagePosition->occurrence);
    write32(19, imagePosition->chapterCrc);
    write32(23, imagePosition->chapterSize);
    dataSize = sizeof(data);
  }
  if (!ProgressFile::writeAtomic(epub.getCachePath(), data, dataSize)) {
    return false;
  }
  LOG_DBG("ERS", "Progress saved: spine=%d offset=%u page=%d", spineIndex, visibleTextOffset.value_or(0), pageNumber);
  return true;
}

inline const PageLink* linkAtPoint(const std::vector<PageLink>& links, const int x, const int y, const int marginLeft,
                                   const int marginTop) {
  // Finger slop, plus a floor on the target width: a note marker is often a single superscript
  // digit only a few pixels wide. The box is never grown vertically beyond its own line, so
  // taps on the lines above and below still reach the page-turn zones.
  constexpr int TOUCH_SLOP = 6;
  constexpr int MIN_TOUCH_WIDTH = 28;
  const int pageX = x - marginLeft;
  const int pageY = y - marginTop;
  for (const auto& link : links) {
    if (link.contains(pageX, pageY, TOUCH_SLOP, MIN_TOUCH_WIDTH)) {
      return &link;
    }
  }
  return nullptr;
}

}  // namespace EpubReaderUtils
