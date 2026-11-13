#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Assemble JPEGDEC's raster-ordered blocks into cropped, complete source rows.
class JpegBandBuffer {
 public:
  static constexpr int MAX_ROWS = 16;
  using RowCallback = bool (*)(void*, uint8_t*, int);

  void begin(uint8_t* storage, int maxRows, int fullWidth, int fullHeight, int left, int top, int width, int height,
             RowCallback callback, void* callbackContext) {
    buffer = storage;
    capacityRows = maxRows;
    srcWidth = fullWidth;
    srcHeight = fullHeight;
    cropLeft = left;
    cropTop = top;
    visibleWidth = width;
    visibleHeight = height;
    emit = callback;
    context = callbackContext;
  }

  bool addBlock(const uint8_t* pixels, int stride, int x, int y, int width, int height) {
    if (!pixels || width <= 0 || height <= 0 || height > capacityRows || stride < width || x < 0 || y < 0 ||
        x > srcWidth - width || y > srcHeight - height)
      return false;
    if (bandY < 0 || y != bandY) {
      if (x != 0 || y != (bandY < 0 ? 0 : bandY + bandHeight)) return false;
      if (bandY >= 0 && !flush()) return false;
      bandY = y;
      bandHeight = height;
      nextX = 0;
    }
    if (x != nextX || height != bandHeight) return false;
    nextX += width;

    const int x0 = std::max(x, cropLeft);
    const int x1 = std::min(x + width, cropLeft + visibleWidth);
    const int y0 = std::max(y, cropTop);
    const int y1 = std::min(y + height, cropTop + visibleHeight);
    if (x0 < x1) {
      for (int row = y0; row < y1; ++row) {
        memcpy(buffer + (row - y) * visibleWidth + (x0 - cropLeft), pixels + (row - y) * stride + (x0 - x),
               static_cast<std::size_t>(x1 - x0));
      }
    }
    return true;
  }

  bool finish() { return bandY >= 0 && bandY + bandHeight == srcHeight && flush(); }

 private:
  bool flush() {
    if (nextX != srcWidth) return false;
    const int y0 = std::max(bandY, cropTop);
    const int y1 = std::min(bandY + bandHeight, cropTop + visibleHeight);
    for (int y = y0; y < y1; ++y) {
      if (!emit(context, buffer + (y - bandY) * visibleWidth, y - cropTop)) return false;
    }
    return true;
  }

  uint8_t* buffer{nullptr};
  RowCallback emit{nullptr};
  void* context{nullptr};
  int srcWidth{0};
  int srcHeight{0};
  int cropLeft{0};
  int cropTop{0};
  int visibleWidth{0};
  int visibleHeight{0};
  int capacityRows{0};
  int bandY{-1};
  int bandHeight{0};
  int nextX{0};
};
