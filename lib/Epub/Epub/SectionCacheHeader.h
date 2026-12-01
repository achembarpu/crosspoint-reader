#pragma once

#include <array>
#include <cstdint>
#include <cstring>

#include "ReaderRenderSpec.h"
#include "PublisherFontIdentity.h"

namespace sectionCache {

constexpr size_t LEGACY_HEADER_SIZE = sizeof(uint8_t) + sizeof(int) + sizeof(float) + sizeof(bool) + sizeof(uint8_t) +
                                      sizeof(uint16_t) + sizeof(uint16_t) + sizeof(uint16_t) + sizeof(bool) + sizeof(bool) +
                                      sizeof(uint8_t) + sizeof(bool) + sizeof(uint32_t) * 5 + sizeof(int8_t) +
                                      sizeof(uint8_t) + sizeof(uint8_t);
constexpr size_t GENERATION_BYTES = 16;
constexpr size_t IDENTITY_HEADER_OFFSET = LEGACY_HEADER_SIZE - sizeof(uint16_t) - 5 * sizeof(uint32_t) +
                                          GENERATION_BYTES + sizeof(READER_LAYOUT_REVISION);
// Reserve the shaped-font identity flag, offset and length in v80 now, even
// when the renderer cannot yet produce or validate shaped-cache manifests.
constexpr size_t SHAPED_IDENTITY_BYTES = sizeof(uint8_t) + 2 * sizeof(uint32_t);
constexpr size_t HEADER_SIZE = LEGACY_HEADER_SIZE + GENERATION_BYTES + sizeof(READER_LAYOUT_REVISION) +
                               SHAPED_IDENTITY_BYTES;
static_assert(IDENTITY_HEADER_OFFSET + SHAPED_IDENTITY_BYTES == HEADER_SIZE - sizeof(uint16_t) - 5 * sizeof(uint32_t));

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

// The newly opened file is positioned at the start of its section header.
struct VisibleTextHeader {
  uint16_t pageCount;
  uint32_t tableOffset;
  bool partial;
};

template <typename File>
__attribute__((always_inline)) inline bool readVisibleTextHeader(File& file, uint8_t version, uint8_t partialVersion,
                                                                 VisibleTextHeader& out) {
  const size_t fileSize = file.size();
  const size_t headerBytes = headerSize(version);
  uint8_t header[HEADER_SIZE];
  if (fileSize < headerBytes || file.read(header, headerBytes) != static_cast<int>(headerBytes) ||
      (header[0] != version && header[0] != partialVersion))
    return false;
  std::memcpy(&out.pageCount, header + headerBytes - sizeof(uint32_t) * 5 - sizeof(uint16_t), sizeof(out.pageCount));
  std::memcpy(&out.tableOffset, header + headerBytes - sizeof(uint32_t), sizeof(out.tableOffset));
  out.partial = header[0] == partialVersion;
  const uint64_t tableEnd =
      static_cast<uint64_t>(out.tableOffset) + static_cast<uint64_t>(out.pageCount) * sizeof(uint32_t);
  return out.tableOffset >= headerBytes && tableEnd <= fileSize;
}

template <typename File>
__attribute__((always_inline)) inline bool readVisibleTextOffset(File& file, uint16_t page, uint8_t version,
                                                                 uint8_t partialVersion, uint32_t& result) {
  VisibleTextHeader header;
  if (!readVisibleTextHeader(file, version, partialVersion, header) || page >= header.pageCount) return false;
  const uint64_t entry = static_cast<uint64_t>(header.tableOffset) + static_cast<uint64_t>(page) * sizeof(uint32_t);
  uint32_t value;
  if (!file.seek(entry) || file.read(&value, sizeof(value)) != static_cast<int>(sizeof(value))) return false;
  result = value;
  return true;
}

enum class LoadResult { Loaded, Rebuild, Unavailable };
enum class IdentityMode { Reject, RecoveryOnly, PlanOnly, VerifySources };
struct IdentityOptions {
  IdentityMode mode = IdentityMode::Reject;
  publisherFontManifest::Resolve resolve = nullptr;
  void* context = nullptr;
};
struct Header {
  uint16_t pageCount = 0;
  bool partial = false;
  uint32_t partialBytesConsumed = 0;
  uint32_t partialTotalBytes = 0;
  uint8_t version = 0;
  bool recoveryOnly = false;
  uint32_t identityOffset = 0, identityLength = 0;
};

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
                      bool ignoreLayout = false, bool ignoreGeneration = false, IdentityOptions identity = {}) {
  static_assert(sizeof(bool) == sizeof(uint8_t));
  out.recoveryOnly = identity.mode == IdentityMode::RecoveryOnly || identity.mode == IdentityMode::PlanOnly;
  out.identityOffset = out.identityLength = 0;
  if ((identity.mode == IdentityMode::RecoveryOnly && (!ignoreLayout || !ignoreGeneration)) ||
      ((identity.mode == IdentityMode::PlanOnly || identity.mode == IdentityMode::VerifySources) &&
       (ignoreLayout || ignoreGeneration)))
    return LoadResult::Unavailable;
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
  uint8_t identityFlag = 0;
  uint32_t identityOffset = 0, identityLength = 0;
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
    read(identityFlag);
    read(identityOffset);
    read(identityLength);
    if (identityFlag != 0 && identityFlag != 1) return LoadResult::Unavailable;
    if (!identityFlag && (identityOffset || identityLength)) return LoadResult::Unavailable;
    if (identityFlag && (identity.mode == IdentityMode::Reject ||
                         (identity.mode == IdentityMode::VerifySources && !identity.resolve)))
      return LoadResult::Unavailable;
  }
  if (identity.mode == IdentityMode::PlanOnly && !identityFlag) return LoadResult::Unavailable;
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
      visible - listItems != out.pageCount * sizeof(uint16_t))
    return LoadResult::Unavailable;
  const uint64_t payloadEnd = uint64_t(visible) + visibleBytes + trailerBytes;
  if (identityFlag) {
    constexpr size_t MAX_IDENTITY_BYTES = publisherFontIdentity::HEADER_BYTES + publisherFontManifest::HEADER_BYTES +
                                          publisherFontManifest::MAX_ENTRIES * publisherFontManifest::ENTRY_BYTES;
    if (identityOffset != payloadEnd || identityLength > MAX_IDENTITY_BYTES ||
        uint64_t(identityOffset) + identityLength != end) return LoadResult::Unavailable;
  } else if (payloadEnd != end) {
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
  if (identityFlag) {
    if (!file.seek(identityOffset)) return LoadResult::Unavailable;
    const auto readIdentity = [](void* context, uint8_t* data, size_t count) {
      return static_cast<File*>(context)->read(data, count) == static_cast<int>(count);
    };
    const auto result = identity.mode == IdentityMode::RecoveryOnly || identity.mode == IdentityMode::PlanOnly
        ? publisherFontIdentity::inspectForRecovery(readIdentity, &file, identityLength)
        : publisherFontIdentity::validate(readIdentity, &file, identityLength, identity.resolve, identity.context);
    if (result == publisherFontManifest::Result::Changed) return LoadResult::Rebuild;
    if (result != publisherFontManifest::Result::Valid) return LoadResult::Unavailable;
    out.identityOffset = identityOffset;
    out.identityLength = identityLength;
  }
  return LoadResult::Loaded;
}
}  // namespace sectionCache
