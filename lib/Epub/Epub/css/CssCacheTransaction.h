#pragma once

#include <array>
#include <cstdint>
#include <cstddef>
#include <string>

namespace cssCacheTransaction {
using Generation = std::array<uint8_t, 16>;
// Include four section slots, their interruption artifacts, two HTML files
// per maximum 16-bit spine, and a bounded allowance for saved user data.
inline constexpr size_t MAX_SCAN_ENTRIES = size_t(16) * UINT16_MAX + 4096;
// Callers hold HalStorage::ExclusiveStorage. Legacy .tmp/.bak artifacts never
// belong to this protocol. False means leave every unprovable file untouched.
bool recover(const std::string& cachePath);
// Checked absence for a CSS cache-root path, including FAT short aliases.
bool definitelyAbsent(const std::string& path);
bool begin(const std::string& cachePath, const Generation& generation);
// Stamp only after the stage has been fully synced and closed.
bool markReady(const std::string& cachePath, const Generation& generation);
// Only immediately after markReady, while the same exclusive storage lock is held.
bool finishReadyUnderLock(const std::string& cachePath);
std::string stagePath(const std::string& cachePath);
#if defined(SIMULATOR)
void simulatePowerCut(const char* point);
#endif
}
