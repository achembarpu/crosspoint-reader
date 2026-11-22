#pragma once

#include <cstddef>
#include <cstdint>

// SdFat openNextFile reports both EOF and several I/O or malformed-name errors
// as an empty file. Independently validate/count the raw directory entries,
// then require the iterator to return exactly that many names.
namespace checked_directory {

inline uint8_t fatChecksum(const uint8_t* name) {
  uint8_t sum = 0;
  for (unsigned i = 0; i < 11; ++i) sum = ((sum & 1) ? 0x80 : 0) + (sum >> 1) + name[i];
  return sum;
}

inline uint16_t exfatChecksum(uint16_t sum, const uint8_t* entry, bool primary) {
  for (unsigned i = 0; i < 32; ++i) {
    if (primary && (i == 2 || i == 3)) continue;
    sum = static_cast<uint16_t>(((sum & 1) ? 0x8000 : 0) + (sum >> 1) + entry[i]);
  }
  return sum;
}

template <typename File, typename ShortNameMatch>
bool countEntries(File& dir, size_t& count, ShortNameMatch matchesShortName) {
  count = 0;
  // FAT subdirectories start with a dot entry. exFAT subdirectories
  // have no dot entries. This check is for book cache subdirectories.
  bool exfat = true;
  uint8_t entry[32];
  uint8_t remaining = 0, lfnChecksum = 0;
  uint16_t checksum = 0, expectedChecksum = 0;
  bool expectStream = false;
  for (bool first = true;; first = false) {
    const int n = dir.read(entry, sizeof(entry));
    if (n == 0 || (n == 32 && entry[0] == 0)) return remaining == 0 && dir.getError() == 0;
    if (n != 32) return false;
    if (first) exfat = entry[0] != '.';
    if (exfat) {
      if (!(entry[0] & 0x80)) {
        if (remaining) return false;
        continue;
      }
      if (!remaining) {
        if (entry[0] != 0x85 || entry[1] < 2) return false;
        remaining = entry[1];
        expectedChecksum = entry[2] | (static_cast<uint16_t>(entry[3]) << 8);
        checksum = exfatChecksum(0, entry, true);
        expectStream = true;
        ++count;
      } else {
        if (entry[0] != (expectStream ? 0xc0 : 0xc1)) return false;
        if (expectStream && (!entry[3] || remaining != 1 + (entry[3] + 14) / 15)) return false;
        expectStream = false;
        checksum = exfatChecksum(checksum, entry, false);
        if (--remaining == 0 && checksum != expectedChecksum) return false;
      }
      continue;
    }
    if (entry[0] == 0xe5) {
      if (remaining) return false;
      continue;
    }
    const uint8_t attr = entry[11];
    if (attr == 0x0f) {
      const uint8_t ordinal = entry[0] & 0x1f;
      if ((entry[0] & 0xa0) || !ordinal || ordinal > 20) return false;
      if (entry[0] & 0x40) {
        if (remaining) return false;
        remaining = ordinal;
        lfnChecksum = entry[13];
      }
      if (!remaining || ordinal != remaining || entry[13] != lfnChecksum) return false;
      --remaining;
      // The zero ordinal means a short-name entry must follow the LFN slots.
      if (!remaining) remaining = 0x80;
      continue;
    }
    if (remaining && (remaining != 0x80 || fatChecksum(entry) != lfnChecksum)) return false;
    remaining = 0;
    if (entry[0] == '.') continue;
    if (attr & 0xc0) return false;
    if (!(attr & 0x08)) {
      ++count;
      if (matchesShortName(entry)) return false;
    }
  }
}

}  // namespace checked_directory
