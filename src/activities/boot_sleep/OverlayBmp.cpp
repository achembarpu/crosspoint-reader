#include "OverlayBmp.h"

#include <Bitmap.h>
#include <Logging.h>

bool parseOverlayBmpHeader(HalFile& file, OverlayBmpInfo& info, const bool logErrors) {
  Bitmap::HeaderInfo header;
  const BmpReaderError error = Bitmap::readHeader(file, header);
  if (error != BmpReaderError::Ok) {
    if (logErrors) LOG_ERR("SLP", "Invalid transparent overlay BMP: %s", Bitmap::errorToString(error));
    return false;
  }
  // Overlay rendering assumes 32-bit BGRA bytes, including for BITFIELDS.
  if (header.bpp != 32) {
    if (logErrors) LOG_ERR("SLP", "Transparent overlay must be a 32-bit BGRA BMP");
    return false;
  }
  if (!file.seek(header.dataOffset)) {
    if (logErrors) LOG_ERR("SLP", "Failed to seek transparent overlay pixel data");
    return false;
  }
  info.width = header.width;
  info.height = header.height;
  info.topDown = header.topDown;
  info.dataOffset = header.dataOffset;
  info.rowBytes = header.rowBytes;
  return true;
}
