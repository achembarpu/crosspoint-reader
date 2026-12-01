#pragma once

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

// One StarDict dictionary found under /dictionaries or /.dictionaries: a
// subfolder holding <stem>.idx plus <stem>.dict or <stem>.dict.dz.
struct DictionaryEntry {
  std::string name;  // subfolder name (shown to the user, stored in settings)
  std::string stem;  // index basename without .idx
};

namespace DictionaryRegistry {

// Buffer size, in bytes with the terminator, for a dictionary folder name or
// index stem read from the SD card. SETTINGS.dictionaryName is the same size,
// so every folder the registry lists can be stored as the selected dictionary.
inline constexpr size_t MAX_NAME_BYTES = 128;

// Old settings stored at most 31 bytes. Resolve that truncated value only
// when there is exactly one longer matching folder and no exact folder.
inline int legacySelectionIndex(const std::vector<std::string>& names, const char* saved) {
  if (!saved || std::strlen(saved) != 31) return -1;
  int match = -1;
  for (size_t i = 0; i < names.size(); ++i) {
    if (names[i] == saved) return -1;
    if (names[i].size() > 31 && names[i].compare(0, 31, saved) == 0) {
      if (match >= 0 && names[i] != names[match]) return -1;
      match = static_cast<int>(i);
    }
  }
  return match;
}

// Scan /dictionaries/*/ and /.dictionaries/*/ for dictionaries. Folders with
// multiple index stems are ambiguous and skipped. Result is sorted
// case-insensitively by name.
void discover(std::vector<DictionaryEntry>& out);

// Resolve a folder name to its extensionless base path
// ("/dictionaries/<folder>/<stem>" or "/.dictionaries/<folder>/<stem>").
// Returns false if the folder holds no usable dictionary in either root.
bool resolveBasePath(const char* folderName, std::string& basePathOut);

}  // namespace DictionaryRegistry
