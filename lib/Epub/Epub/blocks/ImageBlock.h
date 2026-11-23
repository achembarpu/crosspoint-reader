#pragma once
#include <HalStorage.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "Block.h"

struct ImageSourcePosition {
  uint32_t offset;
  uint32_t occurrence;

  bool operator==(const ImageSourcePosition& other) const {
    return offset == other.offset && occurrence == other.occurrence;
  }
  bool operator!=(const ImageSourcePosition& other) const { return !(*this == other); }
};

class ImageBlock final : public Block {
 public:
  ImageBlock(const std::string& imagePath, const std::string& srcPath, int16_t width, int16_t height);
  ~ImageBlock() override = default;

  const std::string& getImagePath() const { return imagePath; }
  const std::string& getSourcePath() const { return srcPath; }
  // New cache names retain the byte position of this image in its XHTML.
  // Legacy ordinal names have no source position.
  std::optional<ImageSourcePosition> getSourcePosition() const {
    const size_t slash = imagePath.find_last_of('/');
    size_t pos = slash == std::string::npos ? 0 : slash + 1;
    if (imagePath.compare(pos, 4, "img_") != 0) return std::nullopt;
    pos += 4;
    const size_t spineStart = pos;
    while (pos < imagePath.size() && imagePath[pos] >= '0' && imagePath[pos] <= '9') ++pos;
    if (pos == spineStart || pos + 2 > imagePath.size() || imagePath[pos] != '_' || imagePath[pos + 1] != 'x')
      return std::nullopt;
    pos += 2;
    const auto readNumber = [&](uint32_t& number) {
      const size_t start = pos;
      number = 0;
      while (pos < imagePath.size() && imagePath[pos] >= '0' && imagePath[pos] <= '9') {
        const uint32_t digit = static_cast<uint32_t>(imagePath[pos] - '0');
        if (number > (UINT32_MAX - digit) / 10) return false;
        number = number * 10 + digit;
        ++pos;
      }
      return pos != start;
    };
    ImageSourcePosition result{};
    if (!readNumber(result.offset) || pos >= imagePath.size() || imagePath[pos++] != '_' ||
        !readNumber(result.occurrence) || pos + 1 >= imagePath.size() || imagePath[pos] != '.')
      return std::nullopt;
    return result;
  }
  int16_t getWidth() const { return width; }
  int16_t getHeight() const { return height; }

  bool hasValidCache() const;
  bool needsDecode() const;
  void renderPlaceholder(GfxRenderer& renderer, int x, int y) const;
  static void clearRenderFailures();

  // A page render draws its image up to ~13 times (BW double-refresh plus every
  // grayscale band pass), and each draw streams the whole .pxc off SD. The
  // first draw caches the pixel payload in RAM (chunked, heap-gated, falls back
  // to streaming when it doesn't fit); the reader calls this when the page
  // render completes so nothing stays resident between pages.
  static void releaseRenderCache();

  // Lazy extraction hook: the section build only header-probes images for their
  // dimensions; the file at imagePath is extracted out of the book on first
  // render, via this callback (function pointer + context, not std::function —
  // this is render-loop code). Registered by the reader activity that owns the
  // Epub, cleared on its exit.
  using ExtractFn = bool (*)(void* ctx, const char* srcPath, const char* destPath);
  static void setExtractor(void* ctx, ExtractFn fn);

  BlockType getType() override { return IMAGE_BLOCK; }
  bool isEmpty() override { return false; }

  void render(GfxRenderer& renderer, const int x, const int y);
  bool serialize(HalFile& file);
  static std::unique_ptr<ImageBlock> deserialize(HalFile& file, const std::string& cacheRoot = {});

 private:
  std::string imagePath;
  std::string srcPath;  // book-internal source href; empty once known-extracted
  int16_t width;
  int16_t height;

  static void* extractCtx;
  static ExtractFn extractFn;
};
