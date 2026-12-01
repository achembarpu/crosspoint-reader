#include "ShapedFontManifest.h"

#include <cstring>
#include <limits>

namespace shapedFontManifest {
namespace {
uint32_t read32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}
}  // namespace

bool encode(const Entry& entry, uint8_t (&out)[ENTRY_BYTES]) {
  if (entry.fontId == 0 || entry.style > 3) return false;
  const uint32_t id = static_cast<uint32_t>(entry.fontId);
  for (int i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(id >> (8 * i));
  out[4] = entry.style;
  std::memcpy(out + 5, entry.digest.data(), entry.digest.size());
  return true;
}

Result validate(Read read, void* readContext, uint64_t offset, uint64_t length, Resolve resolve, void* resolveContext) {
  if (!read || !resolve || length < HEADER_BYTES || offset > UINT64_MAX - length) return Result::Invalid;
  uint8_t header[HEADER_BYTES];
  if (!read(readContext, offset, header, sizeof(header))) return Result::Unavailable;
  const uint16_t count = static_cast<uint16_t>(header[1] | (static_cast<uint16_t>(header[2]) << 8));
  if (header[0] != VERSION || count == 0 || count > MAX_FACES ||
      length != HEADER_BYTES + static_cast<uint64_t>(count) * ENTRY_BYTES)
    return Result::Invalid;
  bool changed = false;
  int32_t previousId = std::numeric_limits<int32_t>::min();
  uint8_t previousStyle = 0;
  for (uint16_t index = 0; index < count; ++index) {
    uint8_t bytes[ENTRY_BYTES];
    if (!read(readContext, offset + HEADER_BYTES + static_cast<uint64_t>(index) * ENTRY_BYTES, bytes, sizeof(bytes)))
      return Result::Unavailable;
    const uint32_t bits = read32(bytes);
    int32_t fontId;
    std::memcpy(&fontId, &bits, sizeof(fontId));
    const uint8_t style = bytes[4];
    if (fontId == 0 || style > 3 || (index && (fontId < previousId || (fontId == previousId && style <= previousStyle))))
      return Result::Invalid;
    shapedFontIdentity::Digest actual{};
    if (!resolve(resolveContext, fontId, style, actual)) return Result::Unavailable;
    if (std::memcmp(actual.data(), bytes + 5, actual.size()) != 0) changed = true;
    previousId = fontId;
    previousStyle = style;
  }
  return changed ? Result::Changed : Result::Valid;
}
}  // namespace shapedFontManifest
