#include "Bitmap.h"

#include <Logging.h>

#include <cstdlib>
#include <cstring>
#include <limits>

// ============================================================================
// IMAGE PROCESSING OPTIONS
// ============================================================================
// Dithering is applied when converting high-color BMPs to the display's native
// 2-bit (4-level) grayscale. Images whose palette entries all map to native
// gray levels (0, 85, 170, 255 ±21) are mapped directly without dithering.
// For cover images, dithering is done in JpegToBmpConverter.cpp instead.
constexpr bool USE_ATKINSON = true;  // Use Atkinson dithering instead of Floyd-Steinberg
// ============================================================================

Bitmap::~Bitmap() {
  delete[] errorCurRow;
  delete[] errorNextRow;

  delete atkinsonDitherer;
  delete fsDitherer;
}

namespace {
constexpr size_t BITMAP_HEADER_BYTES = 54;
uint16_t readLE16(const uint8_t* p) { return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8); }

uint32_t readLE32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}
}  // namespace

const char* Bitmap::errorToString(BmpReaderError err) {
  switch (err) {
    case BmpReaderError::Ok:
      return "Ok";
    case BmpReaderError::FileInvalid:
      return "FileInvalid";
    case BmpReaderError::SeekStartFailed:
      return "SeekStartFailed";
    case BmpReaderError::NotBMP:
      return "NotBMP (missing 'BM')";
    case BmpReaderError::DIBTooSmall:
      return "DIBTooSmall (<40 bytes)";
    case BmpReaderError::InvalidHeader:
      return "InvalidHeader (truncated or overlapping image data)";
    case BmpReaderError::BadPlanes:
      return "BadPlanes (!= 1)";
    case BmpReaderError::UnsupportedBpp:
      return "UnsupportedBpp (expected 1, 2, 4, 8, 24, or 32)";
    case BmpReaderError::UnsupportedCompression:
      return "UnsupportedCompression (expected BI_RGB or BI_BITFIELDS for 32bpp)";
    case BmpReaderError::BadDimensions:
      return "BadDimensions";
    case BmpReaderError::ImageTooLarge:
      return "ImageTooLarge (max 2048x3072)";
    case BmpReaderError::PaletteTooLarge:
      return "PaletteTooLarge";

    case BmpReaderError::SeekPixelDataFailed:
      return "SeekPixelDataFailed";
    case BmpReaderError::BufferTooSmall:
      return "BufferTooSmall";

    case BmpReaderError::OomRowBuffer:
      return "OomRowBuffer";
    case BmpReaderError::OomDitherer:
      return "OomDitherer";
    case BmpReaderError::ShortReadRow:
      return "ShortReadRow";
  }
  return "Unknown";
}

BmpReaderError Bitmap::readHeader(HalFile& file, HeaderInfo& info) {
  if (!file) return BmpReaderError::FileInvalid;
  if (!file.seek(0)) return BmpReaderError::SeekStartFailed;
  uint8_t header[BITMAP_HEADER_BYTES];
  if (file.read(header, sizeof(header)) != sizeof(header)) return BmpReaderError::InvalidHeader;

  // --- BMP FILE HEADER ---
  const uint16_t bfType = readLE16(header);
  if (bfType != 0x4D42) return BmpReaderError::NotBMP;

  info.dataOffset = readLE32(header + 10);

  // --- DIB HEADER ---
  const uint32_t biSize = readLE32(header + 14);
  if (biSize < 40) return BmpReaderError::DIBTooSmall;

  info.width = static_cast<int32_t>(readLE32(header + 18));
  const auto rawHeight = static_cast<int32_t>(readLE32(header + 22));
  if (rawHeight == std::numeric_limits<int32_t>::min()) return BmpReaderError::BadDimensions;
  info.topDown = rawHeight < 0;
  info.height = info.topDown ? -rawHeight : rawHeight;

  const uint16_t planes = readLE16(header + 26);
  info.bpp = readLE16(header + 28);
  const uint32_t comp = readLE32(header + 30);
  const bool validBpp =
      info.bpp == 1 || info.bpp == 2 || info.bpp == 4 || info.bpp == 8 || info.bpp == 24 || info.bpp == 32;

  if (planes != 1) return BmpReaderError::BadPlanes;
  if (!validBpp) return BmpReaderError::UnsupportedBpp;
  // Allow BI_RGB (0) for all, and BI_BITFIELDS (3) for 32bpp which is common for BGRA masks.
  if (!(comp == 0 || (info.bpp == 32 && comp == 3))) return BmpReaderError::UnsupportedCompression;

  info.colorsUsed = readLE32(header + 46);
  // BMP spec: colorsUsed==0 means default (2^bpp for paletted formats)
  if (info.colorsUsed == 0 && info.bpp <= 8) info.colorsUsed = 1u << info.bpp;
  if (info.colorsUsed > 256u) return BmpReaderError::PaletteTooLarge;

  if (info.width <= 0 || info.height <= 0) return BmpReaderError::BadDimensions;

  // Safety limits to prevent memory issues on ESP32
  constexpr int MAX_IMAGE_WIDTH = 2048;
  constexpr int MAX_IMAGE_HEIGHT = 3072;
  if (info.width > MAX_IMAGE_WIDTH || info.height > MAX_IMAGE_HEIGHT) {
    return BmpReaderError::ImageTooLarge;
  }

  // Pre-calculate Row Bytes to avoid doing this every row
  info.rowBytes = (info.width * info.bpp + 31) / 32 * 4;

  // Extended DIB headers precede the palette; reject overlap and overflow.
  // BITMAPINFOHEADER stores BI_BITFIELDS masks between the header and palette.
  // Extended DIB headers contain the masks within the header.
  const uint32_t externalMasks = comp == 3 && biSize == 40 ? 12 : 0;
  if (comp == 3 && biSize > 40 && biSize < 52) return BmpReaderError::InvalidHeader;
  const uint64_t paletteStart = 14ull + biSize + externalMasks;
  const uint64_t paletteEnd = paletteStart + 4ull * info.colorsUsed;
  if (paletteEnd > info.dataOffset || info.dataOffset > file.fileSize64()) return BmpReaderError::InvalidHeader;
  info.paletteOffset = static_cast<uint32_t>(paletteStart);
  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::parseHeaders() {
  HeaderInfo info;
  const BmpReaderError headerError = readHeader(file, info);
  if (headerError != BmpReaderError::Ok) return headerError;
  width = info.width;
  height = info.height;
  rowBytes = info.rowBytes;
  bfOffBits = info.dataOffset;
  colorsUsed = info.colorsUsed;
  bpp = info.bpp;
  topDown = info.topDown;
  if (colorsUsed > 0 && info.paletteOffset != BITMAP_HEADER_BYTES && !file.seek(info.paletteOffset)) {
    return BmpReaderError::InvalidHeader;
  }

  for (int i = 0; i < 256; i++) paletteLum[i] = static_cast<uint8_t>(i);
  if (colorsUsed > 0) {
    for (uint32_t i = 0; i < colorsUsed; i++) {
      uint8_t rgb[4];
      if (file.read(rgb, 4) != 4) return BmpReaderError::InvalidHeader;
      paletteLum[i] = (77u * rgb[2] + 150u * rgb[1] + 29u * rgb[0]) >> 8;
    }
  }

  if (!file.seek(bfOffBits)) {
    return BmpReaderError::SeekPixelDataFailed;
  }

  // Check if palette luminances map cleanly to the display's 4 native gray levels.
  // Native levels are 0, 85, 170, 255 — i.e. values where (lum >> 6) is lossless.
  // If all palette entries are near a native level, we can skip dithering entirely.
  nativePalette = bpp <= 2;  // 1-bit and 2-bit are always native
  if (!nativePalette && colorsUsed > 0) {
    nativePalette = true;
    for (uint32_t i = 0; i < colorsUsed; i++) {
      const uint8_t lum = paletteLum[i];
      const uint8_t level = lum >> 6;            // quantize to 0-3
      const uint8_t reconstructed = level * 85;  // back to 0, 85, 170, 255
      if (lum > reconstructed + 21 || lum + 21 < reconstructed) {
        nativePalette = false;  // luminance is too far from any native level
        break;
      }
    }
  }

  // Decide pixel processing strategy:
  //  - Native palette → direct mapping, no processing needed
  //  - High-color + dithering enabled → error-diffusion dithering (Atkinson or Floyd-Steinberg)
  //  - High-color + dithering disabled → simple quantization (no error diffusion)
  const bool highColor = !nativePalette;
  if (highColor && dithering) {
    if (USE_ATKINSON) {
      atkinsonDitherer = new (std::nothrow) AtkinsonDitherer(width, originalThresholds);
      if (!atkinsonDitherer || !atkinsonDitherer->isValid()) {
        delete atkinsonDitherer;
        atkinsonDitherer = nullptr;
        LOG_ERR("BMP", "OOM: Atkinson ditherer or row buffers");
        return BmpReaderError::OomDitherer;
      }
    } else {
      fsDitherer = new (std::nothrow) FloydSteinbergDitherer(width, originalThresholds);
      if (!fsDitherer || !fsDitherer->isValid()) {
        delete fsDitherer;
        fsDitherer = nullptr;
        LOG_ERR("BMP", "OOM: Floyd-Steinberg ditherer or row buffers");
        return BmpReaderError::OomDitherer;
      }
    }
  }

  return BmpReaderError::Ok;
}

// packed 2bpp output, 0 = black, 1 = dark gray, 2 = light gray, 3 = white
BmpReaderError Bitmap::readNextRow(uint8_t* data, uint8_t* rowBuffer) const {
  // Note: rowBuffer should be pre-allocated by the caller to size 'rowBytes'
  if (file.read(rowBuffer, rowBytes) != rowBytes) return BmpReaderError::ShortReadRow;

  prevRowY += 1;

  uint8_t* outPtr = data;
  uint8_t currentOutByte = 0;
  int bitShift = 6;
  int currentX = 0;

  // Helper lambda to pack 2bpp color into the output stream
  auto packPixel = [&](const uint8_t lum) {
    uint8_t color;
    if (atkinsonDitherer) {
      color = atkinsonDitherer->processPixel(adjustPixel(lum), currentX);
    } else if (fsDitherer) {
      color = fsDitherer->processPixel(adjustPixel(lum), currentX);
    } else {
      if (nativePalette) {
        // Palette matches native gray levels: direct mapping (still apply brightness/contrast/gamma)
        color = static_cast<uint8_t>(adjustPixel(lum) >> 6);
      } else {
        // Non-native palette with dithering disabled: simple quantization
        color = quantize(adjustPixel(lum), currentX, prevRowY);
      }
    }
    currentOutByte |= (color << bitShift);
    if (bitShift == 0) {
      *outPtr++ = currentOutByte;
      currentOutByte = 0;
      bitShift = 6;
    } else {
      bitShift -= 2;
    }
    currentX++;
  };

  uint8_t lum;

  switch (bpp) {
    case 32: {
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++) {
        lum = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
        packPixel(lum);
        p += 4;
      }
      break;
    }
    case 24: {
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++) {
        lum = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
        packPixel(lum);
        p += 3;
      }
      break;
    }
    case 8: {
      for (int x = 0; x < width; x++) {
        packPixel(paletteLum[rowBuffer[x]]);
      }
      break;
    }
    case 4: {
      for (int x = 0; x < width; x++) {
        const uint8_t nibble = (x & 1) ? (rowBuffer[x >> 1] & 0x0F) : (rowBuffer[x >> 1] >> 4);
        packPixel(paletteLum[nibble]);
      }
      break;
    }
    case 2: {
      for (int x = 0; x < width; x++) {
        lum = paletteLum[(rowBuffer[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03];
        packPixel(lum);
      }
      break;
    }
    case 1: {
      for (int x = 0; x < width; x++) {
        // Get palette index (0 or 1) from bit at position x
        const uint8_t palIndex = (rowBuffer[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0;
        // Use palette lookup for proper black/white mapping
        lum = paletteLum[palIndex];
        packPixel(lum);
      }
      break;
    }
    default:
      return BmpReaderError::UnsupportedBpp;
  }

  if (atkinsonDitherer)
    atkinsonDitherer->nextRow();
  else if (fsDitherer)
    fsDitherer->nextRow();

  // Flush remaining bits if width is not a multiple of 4
  if (bitShift != 6) *outPtr = currentOutByte;

  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::readRowGray(const int y, uint8_t* gray, uint8_t* rowBuffer) const {
  if (y < 0 || y >= height) return BmpReaderError::SeekPixelDataFailed;
  const uint32_t fileRow = topDown ? y : height - 1 - y;
  const uint64_t rowOffset = static_cast<uint64_t>(bfOffBits) + static_cast<uint64_t>(fileRow) * rowBytes;
  if (!file.seek64(rowOffset)) return BmpReaderError::SeekPixelDataFailed;
  if (file.read(rowBuffer, rowBytes) != rowBytes) return BmpReaderError::ShortReadRow;

  switch (bpp) {
    case 32:
    case 24: {
      const int step = bpp / 8;
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++, p += step) gray[x] = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
      break;
    }
    case 8:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[rowBuffer[x]];
      break;
    case 4:
      for (int x = 0; x < width; x++)
        gray[x] = paletteLum[(x & 1) ? (rowBuffer[x >> 1] & 0x0F) : (rowBuffer[x >> 1] >> 4)];
      break;
    case 2:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[(rowBuffer[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03];
      break;
    case 1:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[(rowBuffer[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0];
      break;
    default:
      return BmpReaderError::UnsupportedBpp;
  }
  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::rewindToData() const {
  if (!file.seek(bfOffBits)) {
    return BmpReaderError::SeekPixelDataFailed;
  }

  // Reset dithering when rewinding
  if (fsDitherer) fsDitherer->reset();
  if (atkinsonDitherer) atkinsonDitherer->reset();

  return BmpReaderError::Ok;
}
