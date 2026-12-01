#pragma once

#include <array>
#include <cstdint>
#include <cstring>

#include "ReaderRenderSpec.h"

namespace sectionCache {

constexpr size_t LEGACY_HEADER_SIZE = sizeof(uint8_t) + sizeof(int) + sizeof(float) + sizeof(bool) + sizeof(uint8_t) +
                                      sizeof(uint16_t) + sizeof(uint16_t) + sizeof(uint16_t) + sizeof(bool) +
                                      sizeof(bool) + sizeof(uint8_t) + sizeof(bool) + sizeof(uint32_t) * 5 +
                                      sizeof(int8_t) + sizeof(uint8_t) + sizeof(uint8_t);
constexpr size_t GENERATION_BYTES = 16;
constexpr size_t SHAPED_IDENTITY_BYTES = sizeof(uint8_t) + 2 * sizeof(uint32_t);
constexpr uint8_t HAS_SHAPED_MANIFEST = 1;
constexpr size_t SHAPED_IDENTITY_OFFSET = LEGACY_HEADER_SIZE - sizeof(uint16_t) - 5 * sizeof(uint32_t) +
                                          GENERATION_BYTES + sizeof(READER_LAYOUT_REVISION);
constexpr size_t HEADER_SIZE =
    LEGACY_HEADER_SIZE + GENERATION_BYTES + sizeof(READER_LAYOUT_REVISION) + SHAPED_IDENTITY_BYTES;

// v80 and its partial sentinel are the first generation-bound headers.
constexpr size_t headerSize(uint8_t version) {
  return version == 80 || version == 202 ? HEADER_SIZE : LEGACY_HEADER_SIZE;
}

// Read the page and visible-text lookup offsets from the same header read.
// On success the file is positioned at the requested page. Inline to avoid
// an extra stack frame on embedded targets.
template <typename File>
__attribute__((always_inline)) inline bool seekToPage(File& file, uint32_t page, uint32_t& visibleTextOffset,
                                                      size_t headerBytes = HEADER_SIZE) {
  const size_t fileSize = file.size();
  uint32_t offsets[5];
  if (!file.seek(headerBytes - sizeof(offsets)) ||
      file.read(offsets, sizeof(offsets)) != static_cast<int>(sizeof(offsets)))
    return false;

  const uint64_t pageEntry = static_cast<uint64_t>(offsets[0]) + sizeof(uint32_t) * static_cast<uint64_t>(page);
  const uint64_t visibleEntry = static_cast<uint64_t>(offsets[4]) + sizeof(uint32_t) * static_cast<uint64_t>(page);
  uint32_t pagePos = 0;
  if (offsets[0] < headerBytes || pageEntry + sizeof(uint32_t) > fileSize || !file.seek(pageEntry) ||
      file.read(&pagePos, sizeof(pagePos)) != static_cast<int>(sizeof(pagePos)))
    return false;
  if (offsets[4] < headerBytes || visibleEntry + sizeof(uint32_t) > fileSize || !file.seek(visibleEntry) ||
      file.read(&visibleTextOffset, sizeof(visibleTextOffset)) != static_cast<int>(sizeof(visibleTextOffset)) ||
      pagePos < headerBytes || pagePos >= fileSize)
    return false;
  return file.seek(pagePos);
}

enum class LoadResult { Loaded, Rebuild, Unavailable };
template <typename File>
using ValidateManifest = LoadResult (*)(File&, uint32_t offset, uint32_t length, void* context);

// The newly opened file is positioned at the start of its section header.
struct VisibleTextHeader {
  uint16_t pageCount;
  uint32_t tableOffset;
  bool partial;
};

template <typename File>
__attribute__((always_inline)) inline bool readVisibleTextHeader(File& file, uint8_t version, uint8_t partialVersion,
                                                                 VisibleTextHeader& out,
                                                                 ValidateManifest<File> validateManifest = nullptr,
                                                                 void* manifestContext = nullptr) {
  const size_t fileSize = file.size();
  const size_t headerBytes = headerSize(version);
  uint8_t header[HEADER_SIZE];
  if (fileSize < headerBytes || file.read(header, headerBytes) != static_cast<int>(headerBytes) ||
      (header[0] != version && header[0] != partialVersion))
    return false;
  uint8_t flags = 0;
  uint32_t manifestOffset = 0, manifestLength = 0;
  if (headerBytes == HEADER_SIZE) {
    constexpr size_t flagsOffset = SHAPED_IDENTITY_OFFSET;
    flags = header[flagsOffset];
    std::memcpy(&manifestOffset, header + flagsOffset + 1, sizeof(manifestOffset));
    std::memcpy(&manifestLength, header + flagsOffset + 1 + sizeof(manifestOffset), sizeof(manifestLength));
    if ((flags & ~HAS_SHAPED_MANIFEST) || (!flags && (manifestOffset || manifestLength))) return false;
  }
  std::memcpy(&out.pageCount, header + headerBytes - sizeof(uint32_t) * 5 - sizeof(uint16_t), sizeof(out.pageCount));
  std::memcpy(&out.tableOffset, header + headerBytes - sizeof(uint32_t), sizeof(out.tableOffset));
  out.partial = header[0] == partialVersion;
  const uint64_t tableEnd =
      static_cast<uint64_t>(out.tableOffset) + static_cast<uint64_t>(out.pageCount) * sizeof(uint32_t);
  if (out.tableOffset < headerBytes || tableEnd > fileSize) return false;
  if (flags & HAS_SHAPED_MANIFEST) {
    const uint64_t expected = tableEnd + (out.partial ? 2 * sizeof(uint32_t) : 0);
    if (manifestOffset != expected || manifestLength < 3 || expected + manifestLength != fileSize ||
        !validateManifest ||
        validateManifest(file, manifestOffset, manifestLength, manifestContext) != LoadResult::Loaded)
      return false;
  }
  return true;
}

template <typename File>
__attribute__((always_inline)) inline bool readVisibleTextOffset(File& file, uint16_t page, uint8_t version,
                                                                 uint8_t partialVersion, uint32_t& result,
                                                                 ValidateManifest<File> validateManifest = nullptr,
                                                                 void* manifestContext = nullptr) {
  VisibleTextHeader header;
  if (!readVisibleTextHeader(file, version, partialVersion, header, validateManifest, manifestContext) ||
      page >= header.pageCount)
    return false;
  const uint64_t entry = static_cast<uint64_t>(header.tableOffset) + static_cast<uint64_t>(page) * sizeof(uint32_t);
  uint32_t value;
  if (!file.seek(entry) || file.read(&value, sizeof(value)) != static_cast<int>(sizeof(value))) return false;
  result = value;
  return true;
}

struct Header {
  uint16_t pageCount = 0;
  bool partial = false;
  uint32_t partialBytesConsumed = 0;
  uint32_t partialTotalBytes = 0;
  uint8_t version = 0;
  uint32_t manifestOffset = 0;
  uint32_t manifestLength = 0;
};

// A page-number-only position has no slot identity. Return a candidate only
// when exactly one checked layout exists and every other slot is known absent.
struct RecoverySlot {
  LoadResult result;
  bool present;
  bool hasData;
};
inline int unambiguousRecoverySlot(const RecoverySlot* slots, size_t count) {
  int selected = -1;
  for (size_t i = 0; i < count; ++i) {
    if (slots[i].result == LoadResult::Unavailable ||
        (slots[i].present && slots[i].hasData && slots[i].result != LoadResult::Loaded))
      return -1;
    if (slots[i].result == LoadResult::Loaded) {
      if (selected >= 0) return -1;
      selected = static_cast<int>(i);
    }
  }
  return selected;
}

// A complete cache covers the chapter. Prefer a peer partial only if it
// contains more finished pages than the current partial.
inline bool preferSectionPeer(const Header& current, const Header& peer) {
  return current.partial && (!peer.partial || peer.pageCount > current.pageCount);
}

template <typename File>
bool stampSectionSlot(File& file, uint8_t version) {
  // The version byte stays incomplete until the layout data and header
  // offsets are on the card. Closing persists the last change.
  return file.sync() && file.seek(0) && file.write(&version, sizeof(version)) == sizeof(version) && file.close();
}

// Read the existing serialized fields in one operation. A short read or failed
// seek is ambiguous; the caller must not replace or delete the old cache.
template <typename File>
LoadResult readHeader(File& file, const ReaderRenderSpec& spec, uint8_t version, uint8_t partialVersion, Header& out,
                      bool ignoreLayout = false, bool ignoreGeneration = false,
                      ValidateManifest<File> validateManifest = nullptr, void* manifestContext = nullptr) {
  static_assert(sizeof(bool) == sizeof(uint8_t));
  const size_t headerBytes = headerSize(version);
  std::array<uint8_t, HEADER_SIZE> bytes{};
  const int bytesRead = file.read(bytes.data(), headerBytes);
  if (bytesRead <= 0) return LoadResult::Unavailable;
  if (bytes[0] != version && bytes[0] != partialVersion) return LoadResult::Rebuild;
  if (bytesRead != static_cast<int>(headerBytes)) return LoadResult::Unavailable;
  size_t pos = 0;
  const auto read = [&](auto& value) {
    std::memcpy(&value, bytes.data() + pos, sizeof(value));
    pos += sizeof(value);
  };
  uint8_t fileVersion = 0;
  ReaderRenderSpec cached;
  uint8_t extraSpacing = 0, hyphenation = 0, embeddedStyle = 0, focus = 0;
  uint32_t lut = 0, anchors = 0, paragraphs = 0, listItems = 0, visible = 0;
  uint8_t identityFlags = 0;
  out.manifestOffset = 0;
  out.manifestLength = 0;
  read(fileVersion);
  out.version = fileVersion;
  read(cached.fontId);
  read(cached.lineCompression);
  read(extraSpacing);
  read(cached.paragraphIndentSpaces);
  read(cached.paragraphAlignment);
  read(cached.viewportWidth);
  read(cached.viewportHeight);
  read(hyphenation);
  read(embeddedStyle);
  read(cached.imageRendering);
  read(focus);
  read(cached.characterSpacing);
  read(cached.wordSpacingPercent);
  if (headerBytes == HEADER_SIZE) {
    read(cached.cssGeneration);
    if (!ignoreGeneration && cached.cssGeneration != spec.cssGeneration) return LoadResult::Rebuild;
    uint8_t layoutRevision = 0;
    read(layoutRevision);
    if (!ignoreGeneration && layoutRevision != READER_LAYOUT_REVISION) return LoadResult::Rebuild;
    read(identityFlags);
    read(out.manifestOffset);
    read(out.manifestLength);
    if (identityFlags & ~HAS_SHAPED_MANIFEST) return LoadResult::Unavailable;
    if (!(identityFlags & HAS_SHAPED_MANIFEST) && (out.manifestOffset || out.manifestLength))
      return LoadResult::Unavailable;
  }
  read(out.pageCount);
  read(lut);
  read(anchors);
  read(paragraphs);
  read(listItems);
  read(visible);
  if (extraSpacing > 1 || hyphenation > 1 || embeddedStyle > 1 || focus > 1) return LoadResult::Unavailable;
  if (!ignoreLayout &&
      (spec.fontId != cached.fontId || spec.lineCompression != cached.lineCompression ||
       spec.extraParagraphSpacing != (extraSpacing != 0) ||
       spec.paragraphIndentSpaces != cached.paragraphIndentSpaces ||
       spec.paragraphAlignment != cached.paragraphAlignment || spec.viewportWidth != cached.viewportWidth ||
       spec.viewportHeight != cached.viewportHeight || spec.hyphenationEnabled != (hyphenation != 0) ||
       spec.embeddedStyle != (embeddedStyle != 0) || spec.imageRendering != cached.imageRendering ||
       spec.focusReadingEnabled != (focus != 0) || spec.characterSpacing != cached.characterSpacing ||
       spec.wordSpacingPercent != cached.wordSpacingPercent))
    return LoadResult::Rebuild;
  out.partial = fileVersion == partialVersion;
  const size_t end = file.size();
  const size_t visibleBytes = out.pageCount * sizeof(uint32_t);
  const size_t trailerBytes = out.partial ? 2 * sizeof(uint32_t) : 0;
  if (lut < headerBytes || lut > anchors || anchors > paragraphs || paragraphs > listItems || listItems > visible ||
      visible > end || anchors - lut != out.pageCount * sizeof(uint32_t) || paragraphs - anchors < sizeof(uint16_t) ||
      listItems - paragraphs != (out.pageCount + 1u) * sizeof(uint16_t) ||
      visible - listItems != out.pageCount * sizeof(uint16_t) || end - visible < visibleBytes + trailerBytes)
    return LoadResult::Unavailable;
  const size_t tableEnd = visible + visibleBytes + trailerBytes;
  if (identityFlags & HAS_SHAPED_MANIFEST) {
    if (out.manifestOffset != tableEnd || out.manifestLength < 3 || out.manifestLength != end - tableEnd)
      return LoadResult::Unavailable;
  } else if (tableEnd != end) {
    return LoadResult::Unavailable;
  }
  if (out.partial) {
    if (!out.pageCount || !file.seek(visible + visibleBytes)) return LoadResult::Unavailable;
    uint32_t values[2];
    if (file.read(values, sizeof(values)) != static_cast<int>(sizeof(values))) return LoadResult::Unavailable;
    if (values[0] > values[1]) return LoadResult::Unavailable;
    out.partialBytesConsumed = values[0];
    out.partialTotalBytes = values[1];
  }
  if (identityFlags & HAS_SHAPED_MANIFEST) {
    // Never expose stored glyph IDs without proving the source face matches.
    if (!validateManifest) return LoadResult::Unavailable;
    return validateManifest(file, out.manifestOffset, out.manifestLength, manifestContext);
  }
  return LoadResult::Loaded;
}
}  // namespace sectionCache
