#pragma once

#include <cstddef>
#include <cstdint>

#include "ShapedFontIdentity.h"

namespace shapedFontManifest {

constexpr uint8_t VERSION = 1;
constexpr uint16_t MAX_FACES = 256;
constexpr size_t HEADER_BYTES = 3;
constexpr size_t ENTRY_BYTES = 4 + 1 + shapedFontIdentity::Digest{}.size();

struct Entry {
  int32_t fontId = 0;
  uint8_t style = 0;
  shapedFontIdentity::Digest digest{};
};

enum class Result { Valid, Changed, Unavailable, Invalid };
using Read = shapedFontIdentity::Read;
// Resolves the current source for the stored locator and computes its digest.
using Resolve = bool (*)(void* context, int32_t fontId, uint8_t style, shapedFontIdentity::Digest& out);

// Entries are sorted by signed font ID, then style, and must be unique. This
// validates a trailer using one record of scratch; callers must preserve old
// files on Unavailable and use old pages only for explicit position recovery.
bool encode(const Entry& entry, uint8_t (&out)[ENTRY_BYTES]);
Result validate(Read read, void* readContext, uint64_t offset, uint64_t length, Resolve resolve, void* resolveContext);

}  // namespace shapedFontManifest
