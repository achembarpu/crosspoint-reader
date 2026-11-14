#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

// Durable bindings for a future reader-state resolver. This registry does not
// authenticate book contents, migrate legacy files, or enable book moves.
// Callers must verify the complete book digest, canonical FAT spelling and
// ownership of legacy state before binding or using a returned record.
namespace bookowner {
constexpr size_t MAX_BOOK_PATH = 512;
constexpr size_t MAX_CACHE_PATH = 128;
constexpr size_t MAX_BOOKMARK_PATH = 512;
constexpr size_t MAX_CLIPPING_PATH = 128;

using OwnerId = std::array<uint8_t, 16>;
using ContentDigest = std::array<uint8_t, 32>;

// Allocate large Binding objects with makeUniqueNoThrow, not on a task stack.
struct Binding {
  std::array<char, MAX_BOOK_PATH> path{};
  std::array<char, MAX_CACHE_PATH> cachePath{};
  std::array<char, MAX_BOOKMARK_PATH> bookmarkPath{};
  std::array<char, MAX_CLIPPING_PATH> clippingPath{};
  OwnerId owner{};
  ContentDigest digest{};
  uint64_t contentSize = 0;
};

// Lexical locations only: their existence or ownership is not established by
// deriving them. Callers must verify and reserve the namespace before writing.
struct OwnerStatePaths {
  std::array<char, MAX_CACHE_PATH> cache{};
  std::array<char, MAX_CACHE_PATH> bookmarks{};
  std::array<char, MAX_CACHE_PATH> clippings{};
  std::array<char, MAX_CACHE_PATH> key{};
  std::array<char, MAX_CACHE_PATH> rights{};
};

enum class Result {
  Ok,
  NotInitialized,
  Missing,
  Retired,
  Conflict,
  Invalid,
  Unavailable,
};

// Creation is explicit. Existing unknown files are never adopted or removed.
Result initialize();
// Checks the NVS root and whether an uninitialized store is definitely absent.
// A successful result does not verify ledger contents; lookup does that.
Result status();
// NotInitialized means no registry was created, not that legacy state is
// unowned. Missing means the path has no ledger entry. Retired must never fall
// back to legacy state. Unavailable is always fail-closed.
Result lookup(const std::string& path, Binding& result);
// Returns the owner reserving any one of the three legacy locations; conflicts
// and unavailable storage must never be treated as an unclaimed location.
Result lookupReservation(const Binding& candidate, OwnerId& owner);
// Reserve all three locations and bind one previously unused owner atomically.
Result claim(const Binding& binding);
// Rebind an owner and retire its old path in one committed ledger record.
Result move(const std::string& from, const std::string& to, const OwnerId& expectedOwner);

// Does not touch the filesystem or grant permission to use an existing path.
bool ownerStatePaths(const OwnerId& owner, OwnerStatePaths& paths);

enum AssociationItem : uint8_t {
  Cache = 1 << 0,
  Bookmarks = 1 << 1,
  Clippings = 1 << 2,
  Key = 1 << 3,
  Rights = 1 << 4,
};
constexpr uint8_t ALL_ASSOCIATION_ITEMS = Cache | Bookmarks | Clippings | Key | Rights;

// Persist/cancel explicit decisions to associate the selected legacy state. These calls
// do not copy, claim, authenticate, or delete legacy files. An active decision
// blocks moves until cancelled; future import code must make cancellation and
// publication conditional on its own recoverable snapshot transaction.
Result beginLegacyAssociation(const std::string& path, const OwnerId& expectedOwner, uint8_t items);
Result legacyAssociationPending(const std::string& path, const OwnerId& expectedOwner, uint8_t& items);
Result cancelLegacyAssociation(const std::string& path, const OwnerId& expectedOwner, uint8_t items);
}  // namespace bookowner
