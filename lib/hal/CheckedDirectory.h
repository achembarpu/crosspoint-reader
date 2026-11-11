#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// SdFat openNextFile reports both EOF and several I/O or malformed-name errors
// as an empty file. Independently validate/count the raw directory entries,
// then require the iterator to return exactly that many names.
namespace checked_directory {

struct Service {
  void (*run)(void*) = nullptr;
  void* context = nullptr;
  void operator()() const {
    if (run) run(context);
  }
};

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

template <typename File>
bool countEntries(File& dir, uint8_t type, size_t& count, const uint8_t* shortName = nullptr,
                  bool* shortNameFound = nullptr, bool exfatRoot = false, Service service = {}) {
  count = 0;
  if (type != 12 && type != 16 && type != 32 && type != 64) return false;
  if (!dir.seekSet(0)) return false;
  uint8_t entry[32];
  uint8_t remaining = 0, lfnChecksum = 0;
  uint16_t checksum = 0, expectedChecksum = 0;
  bool expectStream = false;
  while (true) {
    service();
    const int n = dir.read(entry, sizeof(entry));
    if (n == 0 || (n == 32 && entry[0] == 0)) return remaining == 0;
    if (n != 32) return false;
    if (type == 64) {
      if (!(entry[0] & 0x80)) {
        if (remaining) return false;
        continue;
      }
      if (!remaining) {
        // exFAT allocation bitmap, uppercase table and volume label are legal
        // root entries but are not returned by openNextFile.
        if (exfatRoot && (entry[0] == 0x81 || entry[0] == 0x82 || entry[0] == 0x83)) continue;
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
      if (shortName && shortNameFound && std::memcmp(entry, shortName, 11) == 0) *shortNameFound = true;
    }
  }
}

template <typename File, typename Visitor>
bool visit(File& dir, uint8_t type, char* name, size_t nameSize, Visitor visitor, const uint8_t* shortName = nullptr,
           bool* shortNameFound = nullptr, bool exfatRoot = false, Service service = {}) {
  size_t count = 0;
  if (!countEntries(dir, type, count, shortName, shortNameFound, exfatRoot, service) || !dir.seekSet(0)) return false;
  for (size_t i = 0; i < count; ++i) {
    service();
    auto entry = dir.openNextFile();
    if (!entry) return false;
    const size_t len = entry.getName(name, nameSize);
    const bool isDir = entry.isDirectory();
    if (!len || len >= nameSize || !entry.close() || !visitor(name, isDir)) return false;
  }
  auto extra = dir.openNextFile();
  if (extra) {
    extra.close();
    return false;
  }
  return true;
}
}  // namespace checked_directory
