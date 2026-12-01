#pragma once

#include "PublisherFontIdentity.h"
#include "SectionCacheHeader.h"

#include <cstdint>
#include <cstring>
#include <limits>

namespace sectionCache {
// Append to an incomplete v80 build slot only. The caller must discard that
// slot on any failure, patch the remaining tables, and sync/stamp the version
// byte last. A verified identity does not itself publish or pin any font.
template <typename File>
publisherFontManifest::Result writePublisherIdentity(File& file, const publisherFontManifest::Collector& entries,
                                                    publisherFontManifest::Resolve resolve, void* context) {
  using publisherFontManifest::Result;
  const size_t start = file.position();
  const size_t length = publisherFontIdentity::HEADER_BYTES + publisherFontManifest::HEADER_BYTES +
                        entries.size() * publisherFontManifest::ENTRY_BYTES;
  if (!entries.size() || entries.size() > publisherFontManifest::MAX_ENTRIES || start < HEADER_SIZE ||
      start != file.size() || start > (std::numeric_limits<uint32_t>::max)() ||
      length > (std::numeric_limits<uint32_t>::max)() - start)
    return Result::Unavailable;
  uint8_t version = 0xff;
  if (!file.seek(0) || file.read(&version, sizeof(version)) != sizeof(version) || version != 0 || !file.seek(start))
    return Result::Unavailable;
  const auto write = [](void* raw, const uint8_t* bytes, size_t count) {
    return static_cast<File*>(raw)->write(bytes, count) == count;
  };
  const auto result = publisherFontIdentity::writeVerified(entries, resolve, context, write, &file);
  if (result != Result::Valid) return result;
  if (file.position() != start + length || file.size() != start + length) return Result::Unavailable;
  uint8_t fields[SHAPED_IDENTITY_BYTES] = {1};
  const uint32_t offset32 = static_cast<uint32_t>(start), length32 = static_cast<uint32_t>(length);
  std::memcpy(fields + 1, &offset32, sizeof(offset32));
  std::memcpy(fields + 1 + sizeof(offset32), &length32, sizeof(length32));
  if (!file.seek(IDENTITY_HEADER_OFFSET) || file.write(fields, sizeof(fields)) != sizeof(fields))
    return Result::Unavailable;
  return Result::Valid;
}
}  // namespace sectionCache
