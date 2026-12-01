#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>
#include <string>

// Two checked, independently allocated bookmark snapshots. The original JSON
// file is never overwritten; it remains the fallback before the first save.
namespace bookmarkSlots {
// The slot uses a 32-bit length and a 36-byte header; FAT files are bounded
// by the same 32-bit size. This does not impose a smaller bookmark-count cap.
constexpr uint32_t MAX_JSON_BYTES = UINT32_MAX - 36U;
enum class ReadResult { Missing, Loaded, Recovered, LoadedWithWarning, Unavailable };
using WritePayload = bool (*)(void* context, HalFile& file, uint32_t& crc);

// Recovered reports that an owned incomplete peer was retired.
// LoadedWithWarning exposes the last verified snapshot read-only when another
// artifact cannot be identified; writes remain blocked until it is resolved.
// A loaded file is positioned at the bounded JSON payload. The caller must
// hold the storage lock until it has read and closed the returned file.
ReadResult open(const std::string& basePath, const std::string& bookPath, HalFile& file, size_t& size,
                bool repairPending = true);
// An ambiguous marker, slot, I/O failure or cross-link leaves all files intact.
bool write(const std::string& basePath, const std::string& bookPath, size_t size, WritePayload writer, void* context);
// Stage a checked owner marker bound to the new exact book path. The source
// marker is not modified; the move journal owns publication and retirement.
bool stageReboundOwner(const std::string& sourceOwner, const std::string& oldBookPath,
                       const std::string& newBookPath, const std::string& stagedOwner);
}  // namespace bookmarkSlots
