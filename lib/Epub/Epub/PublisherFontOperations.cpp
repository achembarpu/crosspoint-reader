#include "PublisherFontOperations.h"

#if CROSSPOINT_VECTOR_FONTS
#include <FtFont.h>
#include <wolfssl/wolfcrypt/sha256.h>

#include <algorithm>
#include <limits>

publisherFontBatch::Inspection PublisherFontOperations::inspect(void*, const uint8_t* bytes, size_t size) {
  if (size > std::numeric_limits<uint32_t>::max()) return publisherFontBatch::Inspection::Unavailable;
  freeink::font::FtFont::FaceInfo info;
  switch (freeink::font::FtFont::inspectMemory(bytes, static_cast<uint32_t>(size), info)) {
    case freeink::font::FtFont::InspectResult::Ok:
      return publisherFontBatch::Inspection::Supported;
    case freeink::font::FtFont::InspectResult::Unsupported:
      return publisherFontBatch::Inspection::Unsupported;
    case freeink::font::FtFont::InspectResult::Unavailable:
    default:
      return publisherFontBatch::Inspection::Unavailable;
  }
}

bool PublisherFontOperations::hash(void* raw, const uint8_t* bytes, size_t size,
                                   publisherFontManifest::Digest& output) {
  if ((!bytes && size) || !raw) return false;
  auto& self = *static_cast<PublisherFontOperations*>(raw);
  wc_Sha256 sha;
  if (wc_InitSha256(&sha) != 0) return false;
  bool okay = true;
  for (size_t offset = 0; offset < size;) {
    if (self.yield_) self.yield_(self.yieldContext_);
    const auto count = static_cast<word32>(std::min<size_t>(16 * 1024, size - offset));
    if (wc_Sha256Update(&sha, bytes + offset, count) != 0) { okay = false; break; }
    offset += count;
  }
  publisherFontManifest::Digest digest{};
  if (okay) okay = wc_Sha256Final(&sha, digest.data()) == 0;
  wc_Sha256Free(&sha);
  if (okay) output = digest;
  return okay;
}
#endif
