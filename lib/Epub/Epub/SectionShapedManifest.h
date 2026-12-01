#pragma once

#include <ShapedFontManifest.h>
#include <cstdint>
#include <limits>

#include "SectionCacheHeader.h"

namespace sectionCache {
// Append the manifest and patch the reserved v80 header only after identities
// were checked twice. On any failure the caller discards the unpublished slot.
template <typename File>
bool writeShapedManifest(File& file, const shapedFontManifest::Collector& entries,
                         shapedFontManifest::Resolve resolve, void* context) {
  if (entries.failed()) return false;
  if (!entries.size()) return true;
  const size_t start = file.position();
  const size_t length = shapedFontManifest::HEADER_BYTES + entries.size() * shapedFontManifest::ENTRY_BYTES;
  if (start > std::numeric_limits<uint32_t>::max() || length > std::numeric_limits<uint32_t>::max() - start)
    return false;
  const auto write = [](void* ctx, const uint8_t* bytes, size_t count) {
    return static_cast<File*>(ctx)->write(bytes, count) == count;
  };
  if (shapedFontManifest::writeVerified(entries, resolve, context, write, &file) != shapedFontManifest::Result::Valid)
    return false;
  const auto end = file.position();
  const uint8_t flags = HAS_SHAPED_MANIFEST;
  const uint32_t offset32 = static_cast<uint32_t>(start), length32 = static_cast<uint32_t>(length);
  return end == start + length && file.seek(SHAPED_IDENTITY_OFFSET) && file.write(&flags, sizeof(flags)) == sizeof(flags) &&
         file.write(reinterpret_cast<const uint8_t*>(&offset32), sizeof(offset32)) == sizeof(offset32) &&
         file.write(reinterpret_cast<const uint8_t*>(&length32), sizeof(length32)) == sizeof(length32) && file.seek(end);
}
}  // namespace sectionCache
