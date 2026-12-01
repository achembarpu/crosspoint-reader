#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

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
// Changed means the locator was resolved but now names a different face;
// Unavailable means it could not be read or resolved safely.
enum class ResolveResult { Available, Changed, Unavailable };
using Resolve = ResolveResult (*)(void* context, int32_t fontId, uint8_t style, shapedFontIdentity::Digest& out);

// A section build records each actual face before the first shape operation.
// A failed allocation or identity read poisons the build until it is discarded.
class Collector {
 public:
  bool record(int32_t fontId, uint8_t style, Resolve resolve, void* context);
  // Reacquire an existing face after eviction and reject changed source bytes.
  bool refresh(int32_t fontId, uint8_t style, Resolve resolve, void* context);
  bool contains(int32_t fontId, uint8_t style) const;
  bool covers(const Collector& required) const;
  Result verify(Resolve resolve, void* context) const;
  bool failed() const { return failed_; }
  uint16_t size() const { return count_; }
  const Entry& operator[](uint16_t index) const { return entries_[index]; }

 private:
  std::unique_ptr<Entry[]> entries_;
  uint16_t count_ = 0;
  uint16_t capacity_ = 0;
  bool failed_ = false;
};

// Stream a complete non-empty manifest; the caller must discard its output
// on failure and verify the collected identities again before publication.
using Write = bool (*)(void* context, const uint8_t* bytes, size_t count);
bool write(const Collector& entries, Write writeBytes, void* context);
// Recheck source identity both before and after writing. A non-Valid result
// requires discarding the entire unpublished section, including partial bytes.
Result writeVerified(const Collector& entries, Resolve resolve, void* resolveContext, Write writeBytes,
                     void* writeContext);

// Entries are sorted by signed font ID, then style, and must be unique. This
// validates a trailer using one record of scratch; callers must preserve old
// files on Unavailable and use old pages only for explicit position recovery.
bool encode(const Entry& entry, uint8_t (&out)[ENTRY_BYTES]);
Result validate(Read read, void* readContext, uint64_t offset, uint64_t length, Resolve resolve, void* resolveContext);
// Check the manifest framing and sorted locators without consulting current fonts.
// This only authorizes extracting source positions from an old layout, never drawing it.
Result inspectForRecovery(Read read, void* readContext, uint64_t offset, uint64_t length);
// Require every freshly prepared page face to appear with the same digest.
// A missing entry is invalid, not authorization to draw with a substitute.
Result validateRequiredFaces(Read read, void* readContext, uint64_t offset, uint64_t length,
                             const Collector& required);

}  // namespace shapedFontManifest
