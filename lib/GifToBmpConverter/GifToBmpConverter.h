#pragma once

#include <HalStorage.h>

class Print;

class GifToBmpConverter {
  static bool gifFileToBmpStreamInternal(HalFile& gifFile, Print& bmpOut, int targetWidth, int targetHeight,
                                         bool oneBit, bool crop = true, bool originalThresholds = false,
                                         Print* grayOut = nullptr);

 public:
  static bool gifFileToBmpStream(HalFile& gifFile, Print& bmpOut, bool crop = true, bool originalThresholds = false);
  static bool gifFileToBmpStreamWithSize(HalFile& gifFile, Print& bmpOut, int targetMaxWidth, int targetMaxHeight,
                                         bool originalThresholds = false);
  static bool gifFileTo1BitBmpStreamWithSize(HalFile& gifFile, Print& bmpOut, int targetMaxWidth, int targetMaxHeight);
  // A successful decode does not guarantee either stream was written fully;
  // callers must check each output independently.
  static bool gifFileToDualBmpStreamsWithSize(HalFile& gifFile, Print& monoOut, Print& grayOut, int targetMaxWidth,
                                              int targetMaxHeight);
};
