#pragma once

#include <HalMemory.h>
#include <Print.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

// A publisher source is resident for as long as FreeType can refer to it.
// This helper reads a single source without replacing an earlier result on
// failure. The owner accounts for every retained capacity across all faces.
namespace publisherFontBytes {
constexpr size_t MAX_FACE_BYTES = 2 * 1024 * 1024;
constexpr size_t MAX_RESIDENT_BYTES = 2 * 1024 * 1024;
constexpr size_t PSRAM_HEADROOM = 2 * 1024 * 1024;
constexpr size_t INITIAL_UNKNOWN_BYTES = 4096;

struct Buffer {
  HalMemory::PsramBuffer bytes;
  size_t size = 0;
  size_t capacity = 0;
};
enum class Result : uint8_t { Ready, Unavailable };

class BufferSink final : public Print {
 public:
  BufferSink(uint8_t* bytes, size_t capacity) : bytes_(bytes), capacity_(capacity) {}
  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t* bytes, size_t count) override {
    if (count > capacity_ - used_) {
      overflow_ = true;
      return 0;
    }
    if (count) memcpy(bytes_ + used_, bytes, count);
    used_ += count;
    return count;
  }
  size_t size() const { return used_; }
  bool overflowed() const { return overflow_; }

 private:
  uint8_t* bytes_;
  size_t capacity_;
  size_t used_ = 0;
  bool overflow_ = false;
};

// `exact` is true only for unencrypted ZIP entry sizes. A protected entry's
// archive size and OriginalLength are merely hints, including when either is
// zero. Only a sink overflow permits a larger bounded retry; other read errors
// are immediately unavailable. The callback must validate its own archive
// access and close before it returns true.
template <typename Read>
Result read(size_t hint, bool exact, size_t residentBytes, Read readSource, Buffer& output) {
  if (residentBytes > MAX_RESIDENT_BYTES || (exact && hint > MAX_FACE_BYTES)) return Result::Unavailable;
  size_t capacity = exact ? std::max<size_t>(hint, 1) : std::clamp(hint, INITIAL_UNKNOWN_BYTES, MAX_FACE_BYTES);
  for (;;) {
    const auto heap = HalMemory::getPsramHeap();
    if (capacity > MAX_RESIDENT_BYTES - residentBytes || heap.freeBytes < PSRAM_HEADROOM ||
        capacity > heap.freeBytes - PSRAM_HEADROOM || heap.largestBlockBytes < capacity)
      return Result::Unavailable;
    auto bytes = HalMemory::allocatePsram(capacity);
    if (!bytes) return Result::Unavailable;
    BufferSink sink(bytes.get(), capacity);
    const bool ok = readSource(sink);
    if (ok && !sink.overflowed() && (!exact || sink.size() == hint)) {
      output = {std::move(bytes), sink.size(), capacity};
      return Result::Ready;
    }
    if (exact || !sink.overflowed() || capacity == MAX_FACE_BYTES) return Result::Unavailable;
    capacity = std::min(capacity * 2, MAX_FACE_BYTES);
  }
}
}  // namespace publisherFontBytes
