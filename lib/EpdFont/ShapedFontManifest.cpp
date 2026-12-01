#include "ShapedFontManifest.h"

#include <cstring>
#include <limits>
#include <new>

namespace shapedFontManifest {
namespace {
uint32_t read32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}
}  // namespace

bool Collector::record(int32_t fontId, uint8_t style, Resolve resolve, void* context) {
  if (failed_) return false;
  if (!fontId || style > 3 || !resolve) {
    failed_ = true;
    return false;
  }
  uint16_t pos = 0;
  while (pos < count_ &&
         (entries_[pos].fontId < fontId || (entries_[pos].fontId == fontId && entries_[pos].style < style)))
    ++pos;
  if (pos < count_ && entries_[pos].fontId == fontId && entries_[pos].style == style) return true;
  if (count_ == MAX_FACES) {
    failed_ = true;
    return false;
  }
  if (count_ == capacity_) {
    const uint16_t next = capacity_ == 0 ? 4 : static_cast<uint16_t>(capacity_ * 2);
    std::unique_ptr<Entry[]> expanded(new (std::nothrow) Entry[next]);
    if (!expanded) {
      failed_ = true;
      return false;
    }
    for (uint16_t i = 0; i < count_; ++i) expanded[i] = entries_[i];
    entries_ = std::move(expanded);
    capacity_ = next;
  }
  Entry entry{fontId, style, {}};
  if (resolve(context, fontId, style, entry.digest) != ResolveResult::Available) {
    failed_ = true;
    return false;
  }
  for (uint16_t i = count_; i > pos; --i) entries_[i] = entries_[i - 1];
  entries_[pos] = entry;
  ++count_;
  return true;
}

bool Collector::contains(const int32_t fontId, const uint8_t style) const {
  if (failed_) return false;
  for (uint16_t i = 0; i < count_; ++i) {
    if (entries_[i].fontId == fontId && entries_[i].style == style) return true;
  }
  return false;
}

bool Collector::covers(const Collector& required) const {
  if (failed_ || required.failed_) return false;
  uint16_t index = 0;
  for (uint16_t wanted = 0; wanted < required.count_; ++wanted) {
    const Entry& entry = required.entries_[wanted];
    while (index < count_ && (entries_[index].fontId < entry.fontId ||
                              (entries_[index].fontId == entry.fontId && entries_[index].style < entry.style)))
      ++index;
    if (index == count_ || entries_[index].fontId != entry.fontId || entries_[index].style != entry.style ||
        entries_[index].digest != entry.digest)
      return false;
  }
  return true;
}

bool Collector::refresh(const int32_t fontId, const uint8_t style, Resolve resolve, void* context) {
  if (failed_) return false;
  for (uint16_t i = 0; i < count_; ++i) {
    if (entries_[i].fontId != fontId || entries_[i].style != style) continue;
    shapedFontIdentity::Digest current{};
    if (!resolve || resolve(context, fontId, style, current) != ResolveResult::Available ||
        current != entries_[i].digest) {
      failed_ = true;
      return false;
    }
    return true;
  }
  return record(fontId, style, resolve, context);
}

Result Collector::verify(Resolve resolve, void* context) const {
  if (failed_ || !resolve) return Result::Unavailable;
  bool changed = false;
  for (uint16_t i = 0; i < count_; ++i) {
    shapedFontIdentity::Digest current{};
    const auto resolved = resolve(context, entries_[i].fontId, entries_[i].style, current);
    if (resolved == ResolveResult::Unavailable) return Result::Unavailable;
    if (resolved == ResolveResult::Changed || current != entries_[i].digest) changed = true;
  }
  return changed ? Result::Changed : Result::Valid;
}

bool encode(const Entry& entry, uint8_t (&out)[ENTRY_BYTES]) {
  if (entry.fontId == 0 || entry.style > 3) return false;
  const uint32_t id = static_cast<uint32_t>(entry.fontId);
  for (int i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(id >> (8 * i));
  out[4] = entry.style;
  std::memcpy(out + 5, entry.digest.data(), entry.digest.size());
  return true;
}

bool write(const Collector& entries, Write writeBytes, void* context) {
  if (entries.failed() || !entries.size() || !writeBytes) return false;
  const uint8_t header[HEADER_BYTES] = {VERSION, static_cast<uint8_t>(entries.size()),
                                        static_cast<uint8_t>(entries.size() >> 8)};
  if (!writeBytes(context, header, sizeof(header))) return false;
  for (uint16_t i = 0; i < entries.size(); ++i) {
    uint8_t bytes[ENTRY_BYTES];
    if (!encode(entries[i], bytes) || !writeBytes(context, bytes, sizeof(bytes))) return false;
  }
  return true;
}

Result writeVerified(const Collector& entries, Resolve resolve, void* resolveContext, Write writeBytes,
                     void* writeContext) {
  const Result before = entries.verify(resolve, resolveContext);
  if (before != Result::Valid) return before;
  if (!write(entries, writeBytes, writeContext)) return Result::Unavailable;
  return entries.verify(resolve, resolveContext);
}

namespace {
Result inspect(Read read, void* readContext, uint64_t offset, uint64_t length, Resolve resolve, void* resolveContext,
               const Collector* required = nullptr) {
  if (!read || length < HEADER_BYTES || offset > UINT64_MAX - length) return Result::Invalid;
  uint8_t header[HEADER_BYTES];
  if (!read(readContext, offset, header, sizeof(header))) return Result::Unavailable;
  const uint16_t count = static_cast<uint16_t>(header[1] | (static_cast<uint16_t>(header[2]) << 8));
  if (header[0] != VERSION || count == 0 || count > MAX_FACES ||
      length != HEADER_BYTES + static_cast<uint64_t>(count) * ENTRY_BYTES)
    return Result::Invalid;
  bool changed = false;
  uint16_t requiredIndex = 0;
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
    if (fontId == 0 || style > 3 ||
        (index && (fontId < previousId || (fontId == previousId && style <= previousStyle))))
      return Result::Invalid;
    if (required && requiredIndex < required->size()) {
      const Entry& wanted = (*required)[requiredIndex];
      if (wanted.fontId < fontId || (wanted.fontId == fontId && wanted.style < style)) return Result::Invalid;
      if (wanted.fontId == fontId && wanted.style == style) {
        if (std::memcmp(wanted.digest.data(), bytes + 5, wanted.digest.size()) != 0) changed = true;
        ++requiredIndex;
      }
    }
    if (resolve) {
      shapedFontIdentity::Digest actual{};
      const auto resolved = resolve(resolveContext, fontId, style, actual);
      if (resolved == ResolveResult::Unavailable) return Result::Unavailable;
      if (resolved == ResolveResult::Changed || std::memcmp(actual.data(), bytes + 5, actual.size()) != 0)
        changed = true;
    }
    previousId = fontId;
    previousStyle = style;
  }
  if (required && requiredIndex != required->size()) return Result::Invalid;
  return changed ? Result::Changed : Result::Valid;
}
}  // namespace

Result validate(Read read, void* readContext, uint64_t offset, uint64_t length, Resolve resolve, void* resolveContext) {
  if (!resolve) return Result::Invalid;
  return inspect(read, readContext, offset, length, resolve, resolveContext);
}

Result inspectForRecovery(Read read, void* readContext, uint64_t offset, uint64_t length) {
  return inspect(read, readContext, offset, length, nullptr, nullptr);
}

Result validateRequiredFaces(Read read, void* readContext, uint64_t offset, uint64_t length,
                             const Collector& required) {
  if (required.failed()) return Result::Unavailable;
  return inspect(read, readContext, offset, length, nullptr, nullptr, &required);
}
}  // namespace shapedFontManifest
