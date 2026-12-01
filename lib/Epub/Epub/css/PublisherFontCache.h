#pragma once

#include "PublisherFontTable.h"

// The caller binds this payload to the CSS generation and checksum in the
// surrounding transaction. On any failure, read leaves the old table intact.
namespace publisherFontCache {
using Write = bool (*)(void* context, const uint8_t* data, size_t size);
using Read = bool (*)(void* context, uint8_t* data, size_t size);
enum class Result : uint8_t { Ok, Invalid, Unavailable, OutOfMemory };

inline bool write(const PublisherFontTable& table, Write output, void* context) {
  if (!output) return false;
  const uint8_t counts[] = {table.familyCount(), table.faceCount(), table.choiceCount()};
  if (!output(context, counts, sizeof(counts))) return false;
  for (uint8_t id = 1; id <= table.familyCount(); ++id) {
    const auto name = table.family(id);
    const uint8_t length = static_cast<uint8_t>(name.size());
    if (!length || !output(context, &length, 1) ||
        !output(context, reinterpret_cast<const uint8_t*>(name.data()), name.size()))
      return false;
  }
  for (uint8_t i = 0; i < table.faceCount(); ++i) {
    const auto& face = *table.face(i);
    const auto path = table.path(face);
    const uint8_t header[] = {face.family, face.style, face.baseLength, face.length,
                              static_cast<uint8_t>(face.weight), static_cast<uint8_t>(face.weight >> 8)};
    if (path.size() != face.length || !output(context, header, sizeof(header)) ||
        !output(context, reinterpret_cast<const uint8_t*>(path.data()), path.size()))
      return false;
  }
  for (uint8_t id = 1; id <= table.choiceCount(); ++id) {
    const uint8_t count = table.choiceSize(id);
    uint8_t encoded[1 + PublisherFontTable::MAX_ALTERNATIVES]{};
    if (count < 2 || count > PublisherFontTable::MAX_ALTERNATIVES) return false;
    encoded[0] = count;
    for (uint8_t i = 0; i < count; ++i) encoded[i + 1] = table.choiceFamily(id, i);
    if (!output(context, encoded, static_cast<size_t>(count) + 1)) return false;
  }
  return true;
}

inline Result readOptional(Read input, void* context, std::unique_ptr<PublisherFontTable>& output) {
  if (!input) return Result::Invalid;
  uint8_t counts[3]{};
  if (!input(context, counts, sizeof(counts))) return Result::Unavailable;
  if (counts[0] > PublisherFontTable::MAX_FAMILIES || counts[1] > PublisherFontTable::MAX_FACES ||
      counts[2] > PublisherFontTable::MAX_CHOICES || (!counts[0] && (counts[1] || counts[2])))
    return Result::Invalid;
  if (!counts[0]) {
    output.reset();
    return Result::Ok;
  }
  auto table = std::unique_ptr<PublisherFontTable>(new (std::nothrow) PublisherFontTable);
  if (!table) return Result::OutOfMemory;
  char scratch[PublisherFontTable::MAX_PATH];
  for (uint8_t i = 0; i < counts[0]; ++i) {
    uint8_t length = 0, id = 0;
    if (!input(context, &length, 1)) return Result::Unavailable;
    if (!length) return Result::Invalid;
    if (!input(context, reinterpret_cast<uint8_t*>(scratch), length)) return Result::Unavailable;
    const auto result = table->internFamily({scratch, length}, id);
    if (result == PublisherFontTable::Result::OutOfMemory) return Result::OutOfMemory;
    if (result != PublisherFontTable::Result::Ok || id != i + 1) return Result::Invalid;
  }
  for (uint8_t i = 0; i < counts[1]; ++i) {
    uint8_t header[6]{};
    if (!input(context, header, sizeof(header))) return Result::Unavailable;
    const uint16_t weight = static_cast<uint16_t>(header[4] | (uint16_t(header[5]) << 8));
    if (!header[3] || header[2] >= header[3] || !weight || weight > 1000) return Result::Invalid;
    if (!input(context, reinterpret_cast<uint8_t*>(scratch), header[3])) return Result::Unavailable;
    const auto result = table->addFace(header[0], header[1], {scratch, header[2]},
                                       {scratch + header[2], static_cast<size_t>(header[3] - header[2])}, weight);
    if (result == PublisherFontTable::Result::OutOfMemory) return Result::OutOfMemory;
    if (result != PublisherFontTable::Result::Ok) return Result::Invalid;
  }
  for (uint8_t i = 0; i < counts[2]; ++i) {
    uint8_t count = 0, id = 0;
    uint8_t alternatives[PublisherFontTable::MAX_ALTERNATIVES]{};
    if (!input(context, &count, 1)) return Result::Unavailable;
    if (count < 2 || count > PublisherFontTable::MAX_ALTERNATIVES) return Result::Invalid;
    if (!input(context, alternatives, count)) return Result::Unavailable;
    const auto result = table->internChoice(alternatives, count, id);
    if (result == PublisherFontTable::Result::OutOfMemory) return Result::OutOfMemory;
    if (result != PublisherFontTable::Result::Ok || id != i + 1) return Result::Invalid;
  }
  output = std::move(table);
  return Result::Ok;
}

inline Result read(Read input, void* context, PublisherFontTable& output) {
  std::unique_ptr<PublisherFontTable> table;
  const auto result = readOptional(input, context, table);
  if (result == Result::Ok) output = table ? std::move(*table) : PublisherFontTable{};
  return result;
}
}  // namespace publisherFontCache
