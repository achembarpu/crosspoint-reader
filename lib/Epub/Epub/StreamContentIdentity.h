#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

namespace stream_content_identity {
using CrcUpdate = uint32_t (*)(uint32_t, const uint8_t*, uint32_t);

// Fingerprint the bytes returned by a decryptor without retaining plaintext.
// Outputs are unchanged when decryption, the sink, or the size check fails.
template <typename Decryptor>
bool read(Decryptor& decryptor, const std::string& item, uint32_t& crc, uint32_t& size, CrcUpdate update,
          void (*yield)(void*) = nullptr, void* yieldContext = nullptr) {
  struct State {
    uint32_t crc = 0;
    uint32_t size = 0;
    CrcUpdate update;
    void (*yield)(void*);
    void* yieldContext;
  } state{0, 0, update, yield, yieldContext};
  if (!update) return false;
  const auto append = [](void* context, const uint8_t* data, size_t length) {
    auto& state = *static_cast<State*>(context);
    if (length > std::numeric_limits<uint32_t>::max() - state.size) return false;
    if (state.yield) state.yield(state.yieldContext);
    state.crc = state.update(state.crc, data, static_cast<uint32_t>(length));
    state.size += static_cast<uint32_t>(length);
    return true;
  };
  if (!decryptor.decryptToSink(item, append, &state)) return false;
  crc = state.crc;
  size = state.size;
  return true;
}
}  // namespace stream_content_identity
