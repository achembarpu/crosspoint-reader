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
  bool filePath(const SdCardFontFileInfo& file, char* out, size_t size) const {
    const int written =
        files.size() == 1 ? std::snprintf(out, size, "fixture") : std::snprintf(out, size, "fixture%u", file.pointSize);
    return written >= 0 && written < static_cast<int>(size);
  }
  const SdCardFontFileInfo* findNearestSize(uint8_t pointSize) const {
    for (const auto& file : files)
      if (file.pointSize == pointSize) return &file;
    return files.empty() ? nullptr : &files[0];
  }
  const SdCardFontFileInfo* findFile(uint8_t pointSize, uint8_t = 0) const {
    for (const auto& file : files)
      if (file.pointSize == pointSize) return &file;
    return nullptr;
  }
};
class SdCardFontRegistry {
 public:
  SdCardFontFamilyInfo family;
  const SdCardFontFamilyInfo* findFamily(const std::string& name) const {
    return family.name == name ? &family : nullptr;
  }
};
