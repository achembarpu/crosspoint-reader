#pragma once

#include <optional>
#include <string>

#include "blocks/ImageBlock.h"

class Epub;

namespace legacyImageSource {
// Resolve an old cached image only if its normalized href occurs exactly once
// in the original XHTML. Failure leaves the old progress record untouched.
std::optional<ImageSourcePosition> findUnique(const Epub& epub, const std::string& spineHref,
                                              const std::string& imageSourceHref, void (*yield)(void*) = nullptr,
                                              void* yieldContext = nullptr);
}  // namespace legacyImageSource
