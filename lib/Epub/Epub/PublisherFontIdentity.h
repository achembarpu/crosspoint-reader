#pragma once

#include "PublisherFontManifest.h"

// Minimal section identity envelope. A future combined or shaped identity must
// use another type/version; readers that do not understand it fail closed.
// The enclosing v80 header owns the complete CSS generation and the checked
// offset/length of this envelope.
namespace publisherFontIdentity {
constexpr uint8_t VERSION = 1;
constexpr uint8_t PUBLISHER = 1;
constexpr size_t HEADER_BYTES = 2;
using publisherFontManifest::Result;

inline Result writeVerified(const publisherFontManifest::Collector& entries, publisherFontManifest::Resolve resolver,
                            void* resolveContext, publisherFontManifest::Write output, void* outputContext) {
  if (!output) return Result::Unavailable;
  const uint8_t header[] = {VERSION, PUBLISHER};
  if (!output(outputContext, header, sizeof(header))) return Result::Unavailable;
  return publisherFontManifest::writeVerified(entries, resolver, resolveContext, output, outputContext);
}

inline Result readHeader(publisherFontManifest::Read input, void* context, size_t length) {
  if (!input || length < HEADER_BYTES) return Result::Invalid;
  uint8_t header[HEADER_BYTES];
  if (!input(context, header, sizeof(header))) return Result::Unavailable;
  if (header[0] != VERSION || header[1] != PUBLISHER) return Result::Unavailable;
  return Result::Valid;
}

inline Result validate(publisherFontManifest::Read input, void* inputContext, size_t length,
                       publisherFontManifest::Resolve resolver, void* resolveContext) {
  const auto header = readHeader(input, inputContext, length);
  if (header != Result::Valid) return header;
  return publisherFontManifest::validate(input, inputContext, length - HEADER_BYTES, resolver, resolveContext);
}

inline Result readPlan(publisherFontManifest::Read input, void* inputContext, size_t length,
                       publisherFontManifest::Plan& output) {
  const auto header = readHeader(input, inputContext, length);
  if (header != Result::Valid) return header;
  return publisherFontManifest::readPlan(input, inputContext, length - HEADER_BYTES, output);
}

// Structural checks alone permit source-position recovery, never page drawing.
inline Result inspectForRecovery(publisherFontManifest::Read input, void* inputContext, size_t length) {
  const auto header = readHeader(input, inputContext, length);
  if (header != Result::Valid) return header;
  return publisherFontManifest::inspectForRecovery(input, inputContext, length - HEADER_BYTES);
}
}  // namespace publisherFontIdentity
