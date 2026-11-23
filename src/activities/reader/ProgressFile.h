#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace ProgressFile {

enum class ReadResult : uint8_t { Missing, Loaded, IoError };
constexpr size_t EPUB_IMAGE_PROGRESS_SIZE = 27;
constexpr size_t EPUB_TEXT_PROGRESS_SIZE = 11;
constexpr uint8_t EPUB_TEXT_PROGRESS_MARKER = 0;
constexpr uint8_t EPUB_IMAGE_PROGRESS_MARKER = 1;
constexpr uint8_t EPUB_PAGE_PROGRESS_MARKER = 2;
struct ImagePosition {
  uint32_t sourceOffset;
  uint32_t occurrence;
  uint32_t chapterCrc;
  uint32_t chapterSize;
  bool operator==(const ImagePosition& other) const {
    return sourceOffset == other.sourceOffset && occurrence == other.occurrence && chapterCrc == other.chapterCrc &&
           chapterSize == other.chapterSize;
  }
  bool operator!=(const ImagePosition& other) const { return !(*this == other); }
};

// An I/O error must not be treated as a first open.
ReadResult read(const std::string& cachePath, uint8_t* data, size_t capacity, size_t& dataSize);

template <size_t Capacity>
ReadResult read(const std::string& cachePath, uint8_t (&data)[Capacity], size_t& dataSize) {
  return read(cachePath, data, Capacity, dataSize);
}

bool preserve(const std::string& cachePath, const uint8_t* data, size_t size);
bool save(const std::string& cachePath, const uint8_t* data, size_t size);

}  // namespace ProgressFile
