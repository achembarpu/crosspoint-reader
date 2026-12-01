#pragma once

#include "css/PublisherFontTable.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

// A CSS generation binds family and face indices to exact names and paths.
// Every family/style outcome must be recomputed against the full ordered face
// list before a cached page can be shown. A missing earlier candidate becoming
// available therefore changes the outcome even if the old face is unchanged.
namespace publisherFontManifest {
constexpr uint8_t VERSION = 1;
constexpr uint8_t NO_FACE = 0xff;
constexpr size_t DIGEST_BYTES = 32;
constexpr size_t MAX_ENTRIES = PublisherFontTable::MAX_FACES * 4;
constexpr size_t HEADER_BYTES = 2;
constexpr size_t ENTRY_BYTES = 3 + DIGEST_BYTES;
using Digest = std::array<uint8_t, DIGEST_BYTES>;
using Generation = std::array<uint8_t, 16>;
struct Entry {
  uint8_t family = 0;
  uint8_t style = 0;
  uint8_t face = NO_FACE;
  Digest digest{};
};
enum class Result : uint8_t { Valid, Changed, Unavailable, Invalid };
enum class ResolveResult : uint8_t { Available, Unavailable };
// A cold open first collects exact family/style requests, then prepares them
// together under one checked archive session. It does not authorize drawing.
struct Plan {
  uint64_t families = 0;
  std::array<uint8_t, PublisherFontTable::MAX_FAMILIES> styles{};
  bool add(uint8_t family, uint8_t style) {
    if (!family || family > styles.size() || style > 3) return false;
    families |= uint64_t(1) << (family - 1);
    styles[family - 1] |= uint8_t(1) << style;
    return true;
  }
  static bool fromMasks(uint64_t familyMask, uint8_t styleMask, Plan& output) {
    if ((styleMask & ~0x0f) || (familyMask && !styleMask)) return false;
    Plan next;
    for (size_t i = 0; i < next.styles.size(); ++i) {
      if (familyMask & (uint64_t(1) << i)) {
        next.families |= uint64_t(1) << i;
        next.styles[i] = styleMask;
      }
    }
    output = next;
    return true;
  }
  bool validFor(size_t familyCount) const {
    if (familyCount > styles.size() || (familyCount < 64 && (families >> familyCount))) return false;
    for (size_t i = 0; i < styles.size(); ++i) {
      if ((styles[i] & ~0x0f) || ((families & (uint64_t(1) << i)) != 0) != (styles[i] != 0)) return false;
    }
    return true;
  }
};
// Available must mean all higher-priority candidates were checked and the
// exact selected plaintext source was SHA-256 hashed. NO_FACE is available
// only when every applicable candidate is confirmed missing or unsupported.
using Resolve = ResolveResult (*)(void*, uint8_t family, uint8_t style, uint8_t& face, Digest& digest);
using Read = bool (*)(void*, uint8_t*, size_t);
using Write = bool (*)(void*, const uint8_t*, size_t);

inline bool valid(const Entry& entry) {
  if (!entry.family || entry.family > PublisherFontTable::MAX_FAMILIES || entry.style > 3 ||
      (entry.face != NO_FACE && entry.face >= PublisherFontTable::MAX_FACES)) return false;
  if (entry.face == NO_FACE)
    for (const auto byte : entry.digest) if (byte) return false;
  return true;
}
inline bool precedes(const Entry& a, const Entry& b) {
  return a.family < b.family || (a.family == b.family && a.style < b.style);
}
inline bool sameOutcome(const Entry& a, const Entry& b) {
  return a.face == b.face && a.digest == b.digest;
}
inline Result resolve(const Entry& expected, Resolve resolver, void* context) {
  if (!valid(expected)) return Result::Invalid;
  if (!resolver) return Result::Unavailable;
  Entry actual{expected.family, expected.style, NO_FACE, {}};
  if (resolver(context, expected.family, expected.style, actual.face, actual.digest) != ResolveResult::Available)
    return Result::Unavailable;
  if (!valid(actual)) return Result::Unavailable;
  return sameOutcome(expected, actual) ? Result::Valid : Result::Changed;
}

class Collector {
 public:
  bool record(const Entry& entry) {
    if (failed_ || !valid(entry)) { failed_ = true; return false; }
    size_t index = 0;
    while (index < count_ && precedes(entries_[index], entry)) ++index;
    if (index < count_ && !precedes(entry, entries_[index])) {
      if (sameOutcome(entry, entries_[index])) return true;
      failed_ = true;
      return false;
    }
    if (count_ == MAX_ENTRIES) { failed_ = true; return false; }
    if (count_ == capacity_) {
      const size_t capacity = std::min(MAX_ENTRIES, capacity_ ? capacity_ * 2 : size_t(4));
      auto next = std::unique_ptr<Entry[]>(new (std::nothrow) Entry[capacity]);
      if (!next) { failed_ = true; return false; }
      for (size_t i = 0; i < count_; ++i) next[i] = entries_[i];
      entries_ = std::move(next);
      capacity_ = capacity;
    }
    for (size_t i = count_; i > index; --i) entries_[i] = entries_[i - 1];
    entries_[index] = entry;
    ++count_;
    return true;
  }
  size_t size() const { return count_; }
  bool failed() const { return failed_; }
  const Entry& operator[](size_t index) const { return entries_[index]; }
  Result verify(Resolve resolver, void* context) const {
    if (failed_) return Result::Unavailable;
    bool changed = false;
    for (size_t i = 0; i < count_; ++i) {
      const auto result = resolve(entries_[i], resolver, context);
      if (result == Result::Changed) changed = true;
      else if (result != Result::Valid) return result;
    }
    return changed ? Result::Changed : Result::Valid;
  }
 private:
  std::unique_ptr<Entry[]> entries_;
  size_t count_ = 0;
  size_t capacity_ = 0;
  bool failed_ = false;
};

inline Result writeVerified(const Collector& entries, Resolve resolver, void* resolveContext, Write output,
                            void* outputContext) {
  if (!output || entries.failed() || !entries.size()) return Result::Unavailable;
  auto result = entries.verify(resolver, resolveContext);
  if (result != Result::Valid) return result;
  const uint8_t header[] = {VERSION, static_cast<uint8_t>(entries.size())};
  if (!output(outputContext, header, sizeof(header))) return Result::Unavailable;
  for (size_t i = 0; i < entries.size(); ++i) {
    const auto& entry = entries[i];
    uint8_t encoded[ENTRY_BYTES] = {entry.family, entry.style, entry.face};
    std::memcpy(encoded + 3, entry.digest.data(), entry.digest.size());
    if (!output(outputContext, encoded, sizeof(encoded))) return Result::Unavailable;
  }
  return entries.verify(resolver, resolveContext);
}

// length is a checked section-trailer extent. No read is attempted outside it.
namespace detail {
inline Result readEntries(Read input, void* inputContext, size_t length, Resolve resolver, void* resolveContext,
                          bool checkSources, Plan* stagedPlan = nullptr) {
  if (!input || length < HEADER_BYTES) return Result::Invalid;
  uint8_t header[HEADER_BYTES];
  if (!input(inputContext, header, sizeof(header))) return Result::Unavailable;
  if (header[0] != VERSION) return Result::Unavailable;  // A future manifest is not a disposable corrupt cache.
  if (!header[1] || header[1] > MAX_ENTRIES ||
      length != HEADER_BYTES + static_cast<size_t>(header[1]) * ENTRY_BYTES) return Result::Invalid;
  Entry previous{};
  bool changed = false;
  for (uint8_t i = 0; i < header[1]; ++i) {
    uint8_t encoded[ENTRY_BYTES];
    if (!input(inputContext, encoded, sizeof(encoded))) return Result::Unavailable;
    Entry entry{encoded[0], encoded[1], encoded[2], {}};
    std::memcpy(entry.digest.data(), encoded + 3, entry.digest.size());
    if (!valid(entry) || (i && !precedes(previous, entry))) return Result::Invalid;
    if (stagedPlan) stagedPlan->add(entry.family, entry.style);
    if (checkSources) {
      const auto result = resolve(entry, resolver, resolveContext);
      if (result == Result::Changed) changed = true;
      else if (result != Result::Valid) return result;
    }
    previous = entry;
  }
  return changed ? Result::Changed : Result::Valid;
}
}  // namespace detail

inline Result validate(Read input, void* inputContext, size_t length, Resolve resolver, void* resolveContext) {
  if (!resolver) return Result::Unavailable;
  return detail::readEntries(input, inputContext, length, resolver, resolveContext, true);
}

// Only publishes a complete, structurally valid plan; later source validation
// and page membership checks are still required before drawing cached pages.
inline Result readPlan(Read input, void* inputContext, size_t length, Plan& output) {
  Plan staged;
  const auto result = detail::readEntries(input, inputContext, length, nullptr, nullptr, false, &staged);
  if (result == Result::Valid) output = staged;
  return result;
}

// Only permits old source-position recovery. It never authorizes drawing pages.
inline Result inspectForRecovery(Read input, void* inputContext, size_t length) {
  return detail::readEntries(input, inputContext, length, nullptr, nullptr, false);
}
}  // namespace publisherFontManifest
