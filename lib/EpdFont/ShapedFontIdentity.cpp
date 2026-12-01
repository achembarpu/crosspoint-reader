#include "ShapedFontIdentity.h"

#include <algorithm>

#if defined(SIMULATOR) && defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#elif defined(SIMULATOR)
#include <openssl/sha.h>
#else
#include <mbedtls/sha256.h>
#endif

namespace shapedFontIdentity {
namespace {
#if defined(SIMULATOR) && defined(__APPLE__)
using HashContext = CC_SHA256_CTX;
bool start(HashContext& ctx) { return CC_SHA256_Init(&ctx) == 1; }
bool update(HashContext& ctx, const uint8_t* bytes, size_t count) {
  return CC_SHA256_Update(&ctx, bytes, static_cast<CC_LONG>(count)) == 1;
}
bool finish(HashContext& ctx, uint8_t* digest) { return CC_SHA256_Final(digest, &ctx) == 1; }
void cleanup(HashContext&) {}
#elif defined(SIMULATOR)
using HashContext = SHA256_CTX;
bool start(HashContext& ctx) { return SHA256_Init(&ctx) == 1; }
bool update(HashContext& ctx, const uint8_t* bytes, size_t count) { return SHA256_Update(&ctx, bytes, count) == 1; }
bool finish(HashContext& ctx, uint8_t* digest) { return SHA256_Final(digest, &ctx) == 1; }
void cleanup(HashContext&) {}
#else
using HashContext = mbedtls_sha256_context;
bool start(HashContext& ctx) {
  mbedtls_sha256_init(&ctx);
  return mbedtls_sha256_starts(&ctx, 0) == 0;
}
bool update(HashContext& ctx, const uint8_t* bytes, size_t count) {
  return mbedtls_sha256_update(&ctx, bytes, count) == 0;
}
bool finish(HashContext& ctx, uint8_t* digest) { return mbedtls_sha256_finish(&ctx, digest) == 0; }
void cleanup(HashContext& ctx) { mbedtls_sha256_free(&ctx); }
#endif
}  // namespace

bool calculate(Read read, void* context, uint64_t length, Digest& out) {
  if (!read || length == 0) return false;
  HashContext hash{};
  if (!start(hash)) {
    cleanup(hash);
    return false;
  }
  uint8_t buffer[256];
  bool ok = true;
  for (uint64_t offset = 0; offset < length;) {
    const size_t count = static_cast<size_t>(std::min<uint64_t>(length - offset, sizeof(buffer)));
    if (!read(context, offset, buffer, count) || !update(hash, buffer, count)) {
      ok = false;
      break;
    }
    offset += count;
  }
  Digest digest{};
  ok = ok && finish(hash, digest.data());
  cleanup(hash);
  if (ok) out = digest;
  return ok;
}
}  // namespace shapedFontIdentity
