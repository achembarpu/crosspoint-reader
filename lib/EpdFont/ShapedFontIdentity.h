#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace shapedFontIdentity {

using Digest = std::array<uint8_t, 32>;

// The caller keeps a stable source open throughout the calculation. A failed
// or short read returns false; `out` is then left unchanged.
using Read = bool (*)(void* context, uint64_t offset, uint8_t* bytes, size_t count);
bool calculate(Read read, void* context, uint64_t length, Digest& out);

}  // namespace shapedFontIdentity
