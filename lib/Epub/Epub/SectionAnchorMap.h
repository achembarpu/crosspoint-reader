#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace sectionCache {

enum class AnchorStatus { Found, NotFound, Unavailable };
struct AnchorResult {
  AnchorStatus status;
  uint16_t page = 0;
};

// The reader starts immediately after the count and must not pass mapEnd.
template <typename File>
AnchorResult findAnchorInMap(File& file, size_t mapEnd, uint16_t count, uint16_t pageCount, std::string_view target) {
  size_t pos = file.position();
  for (uint16_t i = 0; i < count; ++i) {
    if (pos > mapEnd || mapEnd - pos < sizeof(uint32_t)) return {AnchorStatus::Unavailable};
    uint32_t length;
    if (file.read(&length, sizeof(length)) != static_cast<int>(sizeof(length))) return {AnchorStatus::Unavailable};
    pos += sizeof(length);
    if (pos > mapEnd || mapEnd - pos < sizeof(uint16_t) || length > mapEnd - pos - sizeof(uint16_t))
      return {AnchorStatus::Unavailable};
    bool matches = length == target.size();
    size_t offset = 0;
    uint8_t buffer[64];
    if (!matches && length > sizeof(buffer)) {
      if (!file.seek(pos + length)) return {AnchorStatus::Unavailable};
      offset = length;
    }
    while (offset < length) {
      const size_t n = std::min<size_t>(sizeof(buffer), length - offset);
      if (file.read(buffer, n) != static_cast<int>(n)) return {AnchorStatus::Unavailable};
      if (matches && std::memcmp(buffer, target.data() + offset, n) != 0) {
        matches = false;
        if (length - offset - n > sizeof(buffer)) {
          if (!file.seek(pos + length)) return {AnchorStatus::Unavailable};
          offset = length;
          break;
        }
      }
      offset += n;
    }
    pos += length;
    uint16_t page;
    if (file.read(&page, sizeof(page)) != static_cast<int>(sizeof(page))) return {AnchorStatus::Unavailable};
    pos += sizeof(page);
    if (matches) {
      if (page >= pageCount) return {AnchorStatus::Unavailable};
      return {AnchorStatus::Found, page};
    }
  }
  return {AnchorStatus::NotFound};
}
}  // namespace sectionCache
