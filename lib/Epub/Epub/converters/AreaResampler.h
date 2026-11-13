#pragma once

#include <Memory.h>

#include <cstdint>
#include <cstring>
#include <memory>

// Downsample complete grayscale rows with a separable area filter. Dimensions
// must be positive and no destination axis may exceed its source axis.
class AreaResampler {
 public:
  using RowCallback = void (*)(void*, int, const uint32_t*, int);

  bool begin(int sourceWidth, int sourceHeight, int destWidth, int destHeight) {
    if (sourceWidth <= 0 || sourceHeight <= 0 || destWidth <= 0 || destHeight <= 0 || destWidth > sourceWidth ||
        destHeight > sourceHeight || sourceWidth > INT16_MAX || sourceHeight > INT16_MAX)
      return false;
    srcWidth = sourceWidth;
    srcHeight = sourceHeight;
    dstWidth = destWidth;
    dstHeight = destHeight;
    nextSrcY = 0;
    nextDstY = 0;
    sums = makeUniqueNoThrow<uint32_t[]>(dstWidth);
    if (!sums) return false;
    memset(sums.get(), 0, static_cast<size_t>(dstWidth) * sizeof(uint32_t));
    return true;
  }

  // The input row is scratch storage: its first dstWidth bytes are replaced by
  // horizontally filtered values. Cropped input may begin later in the row.
  bool addRow(uint8_t* row, int cropLeft, int srcY, RowCallback emit, void* context) {
    if (srcY != nextSrcY || srcY >= srcHeight) return false;
    ++nextSrcY;
    for (int x = 0; x < dstWidth; ++x) {
      const int start = x * srcWidth;
      const int end = start + srcWidth;
      int sourceX = start / dstWidth;
      int pos = start;
      uint32_t sum = 0;
      while (pos < end) {
        const int next = (sourceX + 1) * dstWidth < end ? (sourceX + 1) * dstWidth : end;
        sum += row[cropLeft + sourceX] * static_cast<uint32_t>(next - pos);
        pos = next;
        ++sourceX;
      }
      row[x] = static_cast<uint8_t>((sum + srcWidth / 2) / srcWidth);
    }

    int pos = srcY * dstHeight;
    const int end = pos + dstHeight;
    while (pos < end) {
      const int boundary = (nextDstY + 1) * srcHeight;
      const int next = boundary < end ? boundary : end;
      const uint32_t weight = static_cast<uint32_t>(next - pos);
      for (int x = 0; x < dstWidth; ++x) sums[x] += row[x] * weight;
      pos = next;
      if (pos == boundary) {
        emit(context, nextDstY, sums.get(), srcHeight);
        ++nextDstY;
        memset(sums.get(), 0, static_cast<size_t>(dstWidth) * sizeof(uint32_t));
      }
    }
    return true;
  }

  bool complete() const { return nextSrcY == srcHeight && nextDstY == dstHeight; }

 private:
  int srcWidth{0};
  int srcHeight{0};
  int dstWidth{0};
  int dstHeight{0};
  int nextSrcY{0};
  int nextDstY{0};
  std::unique_ptr<uint32_t[]> sums;
};
