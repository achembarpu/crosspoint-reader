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
                  bool* shortNameFound = nullptr, bool exfatRoot = false, Service service = {},
                  size_t maxCount = static_cast<size_t>(-1)) {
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
        if (++count > maxCount) return false;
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
      if (++count > maxCount) return false;
      if (shortName && shortNameFound && std::memcmp(entry, shortName, 11) == 0) *shortNameFound = true;
    }
  }
}

// Find a few known ASCII long names without asking SdFat to reconstruct
// every other name by repeatedly seeking through a large FAT directory.
// Short aliases are checked as well; invalid or malformed entries fail closed.
// Keep its FAT/exFAT sequence and checksum checks aligned with countEntries.
template <typename File>
bool findAsciiLongNames(File& dir, uint8_t type, const char* const* names, size_t count,
                        uint8_t& found, Service service = {}, size_t maxCount = static_cast<size_t>(-1)) {
  found = 0;
  if (!names || !count || count > 8 || (type != 12 && type != 16 && type != 32 && type != 64)) return false;
  size_t lengths[8]{};
  for (size_t i = 0; i < count; ++i) {
    if (!names[i]) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(names[i]); *p; ++p)
      if (*p >= 0x80 || ++lengths[i] > 255) return false;
  }
  if (!dir.seekSet(0)) return false;
  auto upper = [](uint16_t c) { return c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c; };
  auto compare = [&](uint8_t mask, size_t offset, uint16_t c) {
    for (size_t i = 0; i < count; ++i) {
      if (!(mask & (1u << i))) continue;
      if (offset >= lengths[i] ? (c != 0 && c != 0xffff) : (upper(c) != upper(names[i][offset])))
        mask &= ~(1u << i);
    }
    return mask;
  };
  uint8_t entry[32], mask = 0, remaining = 0, lfnChecksum = 0, matches = 0;
  uint16_t checksum = 0, expectedChecksum = 0;
  size_t seen = 0, nameOffset = 0;
  bool expectStream = false;
  while (true) {
    service();
    const int n = dir.read(entry, sizeof(entry));
    if (n == 0 || (n == 32 && entry[0] == 0)) {
      if (remaining) return false;
      found = matches;
      return true;
    }
    if (n != 32) return false;
    if (type == 64) {
      if (!(entry[0] & 0x80)) {
        if (remaining) return false;
        continue;
      }
      if (!remaining) {
        if (entry[0] != 0x85 || entry[1] < 2 || ++seen > maxCount) return false;
        remaining = entry[1]; expectedChecksum = entry[2] | (uint16_t(entry[3]) << 8);
        checksum = exfatChecksum(0, entry, true);
        expectStream = true; mask = (1u << count) - 1; nameOffset = 0;
      } else {
        if (entry[0] != (expectStream ? 0xc0 : 0xc1)) return false;
        if (expectStream) {
          if (!entry[3] || remaining != 1 + (entry[3] + 14) / 15) return false;
          for (size_t i = 0; i < count; ++i) if (lengths[i] != entry[3]) mask &= ~(1u << i);
        } else {
          for (unsigned j = 0; j < 15; ++j, ++nameOffset) {
            const uint16_t c = entry[2 + 2*j] | (uint16_t(entry[3 + 2*j]) << 8);
            mask = compare(mask, nameOffset, c);
          }
        }
        expectStream = false;
        checksum = exfatChecksum(checksum, entry, false);
        if (!--remaining) {
          if (checksum != expectedChecksum) return false;
          matches |= mask;
        }
      }
      continue;
    }
    if (entry[0] == 0xe5) {
      if (remaining) return false;
      mask = 0;
      continue;
    }
    const uint8_t attr = entry[11];
    if (attr == 0x0f) {
      const uint8_t ordinal = entry[0] & 0x1f;
      if ((entry[0] & 0xa0) || !ordinal || ordinal > 20) return false;
      if (entry[0] & 0x40) {
        if (remaining) return false;
        remaining = ordinal; lfnChecksum = entry[13];
        mask = (1u << count) - 1;
        const size_t units = ordinal * 13;
        for (size_t i = 0; i < count; ++i)
          if (lengths[i] > units || lengths[i] <= units - 13) mask &= ~(1u << i);
      }
      if (!remaining || ordinal != remaining || entry[13] != lfnChecksum) return false;
      const size_t base = (ordinal - 1) * 13;
      constexpr uint8_t positions[] = {1,3,5,7,9,14,16,18,20,22,24,28,30};
      for (size_t j = 0; j < 13; ++j) {
        const uint8_t p = positions[j];
        mask = compare(mask, base + j, entry[p] | (uint16_t(entry[p + 1]) << 8));
      }
      if (!--remaining) remaining = 0x80;
      continue;
    }
    if (remaining && (remaining != 0x80 || fatChecksum(entry) != lfnChecksum)) return false;
    remaining = 0;
    if (entry[0] == '.') { mask = 0; continue; }
    if (attr & 0xc0) return false;
    if (attr & 0x08) { mask = 0; continue; }
    if (++seen > maxCount) return false;
    matches |= mask;
    char shortName[13]{};
    size_t shortLen = 0;
    for (size_t j = 0; j < 8 && entry[j] != ' '; ++j) shortName[shortLen++] = entry[j];
    if (entry[8] != ' ') {
      shortName[shortLen++] = '.';
      for (size_t j = 8; j < 11 && entry[j] != ' '; ++j) shortName[shortLen++] = entry[j];
    }
    for (size_t i = 0; i < count; ++i) {
      if (lengths[i] != shortLen) continue;
      bool same = true;
      for (size_t j = 0; j < shortLen; ++j)
        if (upper(static_cast<unsigned char>(shortName[j])) != upper(static_cast<unsigned char>(names[i][j]))) same = false;
      if (same) matches |= 1u << i;
    }
    mask = 0;
  }
}

// A caller must not observe matches if closing the scanned directory failed.
template <typename File>
bool findAsciiLongNamesAndClose(File& dir, uint8_t type, const char* const* names, size_t count,
                                uint8_t& found, Service service = {}, size_t maxCount = static_cast<size_t>(-1)) {
  found = 0;
  uint8_t matches = 0;
  const bool scanned = findAsciiLongNames(dir, type, names, count, matches, service, maxCount);
  const bool closed = dir.close();
  if (!scanned || !closed) return false;
  found = matches;
  return true;
}

// Identities need no names: read each short FAT entry / exFAT stream entry
// directly after the full raw-directory validation. This avoids SdFat's
// per-name parent-chain seek and preserves bounded, sequential I/O.
template <typename File, typename Visitor>
bool visitIdentities(File& dir, uint8_t type, Visitor visitor, Service service = {},
                     size_t maxCount = static_cast<size_t>(-1)) {
  size_t expected = 0;
  if (!countEntries(dir, type, expected, nullptr, nullptr, false, service, maxCount) || !dir.seekSet(0)) return false;
  auto read16 = [](const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8); };
  auto read32 = [&](const uint8_t* p) { return read16(p) | (read16(p + 2) << 16); };
  uint8_t entry[32];
  size_t seen = 0;
  uint8_t remaining = 0;
  bool isDir = false;
  while (true) {
    service();
    const int n = dir.read(entry, sizeof(entry));
    if (n == 0 || (n == 32 && entry[0] == 0)) return remaining == 0 && seen == expected;
    if (n != 32) return false;
    if (type == 64) {
      if (!remaining) {
        if (!(entry[0] & 0x80)) continue;
        if (entry[0] != 0x85 || entry[1] < 2) return false;
        remaining = entry[1];
        isDir = (read16(entry + 4) & 0x10) != 0;
      } else {
        if (entry[0] == 0xc0) {
          const uint32_t cluster = read32(entry + 20);
          const uint64_t size = uint64_t(read32(entry + 24)) | (uint64_t(read32(entry + 28)) << 32);
          if (++seen > expected || !visitor(isDir, cluster, size)) return false;
        } else if (entry[0] != 0xc1) return false;
        --remaining;
      }
      continue;
    }
    if (entry[0] == 0xe5 || entry[0] == '.' || entry[11] == 0x0f || (entry[11] & 0x08)) continue;
    if (type != 32 && read16(entry + 20)) return false;
    const uint32_t cluster = read16(entry + 26) | (type == 32 ? read16(entry + 20) << 16 : 0);
    if (++seen > expected || !visitor((entry[11] & 0x10) != 0, cluster, read32(entry + 28))) return false;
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
  if (extra) { extra.close(); return false; }
  return true;
}
}  // namespace checked_directory
