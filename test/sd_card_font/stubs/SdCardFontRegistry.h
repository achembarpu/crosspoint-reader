#pragma once
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

struct SdCardFontFileInfo {
  std::unique_ptr<char[]> name;
  uint8_t pointSize = 8;
  uint8_t style = 0;
};
struct SdCardFontFamilyInfo {
  static constexpr size_t PATH_BUFFER_SIZE = 160;
  std::string name = "Fixture";
  std::vector<SdCardFontFileInfo> files;
  bool filePath(const SdCardFontFileInfo&, char* out, size_t size) const {
    return std::snprintf(out, size, "fixture") < static_cast<int>(size);
  }
  const SdCardFontFileInfo* findNearestSize(uint8_t) const { return files.empty() ? nullptr : &files[0]; }
  const SdCardFontFileInfo* findFile(uint8_t pointSize, uint8_t = 0) const {
    return files.empty() || pointSize != files[0].pointSize ? nullptr : &files[0];
  }
};
