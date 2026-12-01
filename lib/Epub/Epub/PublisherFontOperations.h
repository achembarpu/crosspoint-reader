#pragma once

#include <VectorFontSupport.h>

#if CROSSPOINT_VECTOR_FONTS
#include "PublisherFontBatch.h"

// Production source inspection and hashing. Keep this object alive while its
// Operations callbacks are in use. The optional yield is called during hashes.
class PublisherFontOperations {
 public:
  explicit PublisherFontOperations(void (*yield)(void*) = nullptr, void* context = nullptr)
      : yield_(yield), yieldContext_(context) {}
  publisherFontBatch::Operations callbacks() { return {this, inspect, hash}; }

 private:
  static publisherFontBatch::Inspection inspect(void*, const uint8_t*, size_t);
  static bool hash(void*, const uint8_t*, size_t, publisherFontManifest::Digest&);
  void (*yield_)(void*) = nullptr;
  void* yieldContext_ = nullptr;
};
#endif
