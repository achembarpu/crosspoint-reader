#pragma once

#include <HalStorage.h>
#include <esp_random.h>
#include <esp_rom_crc.h>
#include <strings.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

// Caller holds ExclusiveStorage. Never claim legacy .tmp/.bak files.
namespace clippingTransaction {
using Token = std::array<uint8_t, 16>;
constexpr uint8_t VERSION = 5;
constexpr size_t MAX_PATH = 768;
constexpr char INTENT[] = "/intent";
constexpr char STAGE[] = "/stage";
constexpr char PREVIOUS[] = "/previous";
constexpr char ROOT[] = "/.crosspoint/clippings/.transactions";
constexpr uint8_t MAGIC[] = {'C', 'L', 'T', '1'};
constexpr uint8_t READY[] = {'R', 'D', 'Y', '1'};
constexpr size_t PREFIX = 35;
struct Identity {
  uint32_t cluster = 0, size = 0, crc = 0;
};
struct Intent {
  Token token{};
  Identity old{};
  bool hadOld = false, ownsDirectory = false, ready = false;
  uint32_t size = 0, crc = 0;
};
enum class State { Missing, Valid, Unavailable };
inline uint32_t get32(const uint8_t* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
inline void put32(uint8_t* p, uint32_t x) {
  for (unsigned i = 0; i < 4; ++i) p[i] = uint8_t(x >> (8 * i));
}
constexpr const char* PEERS[] = {"", ".tmp", ".bak", ".deleted", ".migrate.bak", INTENT, STAGE, PREVIOUS};
constexpr uint8_t TRANSACTION_BITS = (1u << 5) | (1u << 6) | (1u << 7);
inline std::string transactionRoot(const std::string&) { return ROOT; }
inline std::string transactionDir(const std::string& base) {
  return transactionRoot(base) + "/" + base.substr(base.rfind('/') + 1);
}
inline std::string peerPath(const std::string& base, size_t index) {
  return index < 5 ? base + PEERS[index] : transactionDir(base) + PEERS[index];
}
// The pinned simulator provides the checked name visitor, while the device
// exposes a raw-name matcher to avoid repeated FAT path lookups.
inline bool findNames(const char* directory, const char* const* names, size_t count, uint8_t& found) {
#if defined(SIMULATOR)
  struct Scan {
    const char* const* names;
    size_t count;
    size_t entries = 0;
    uint8_t matches = 0;
  } scan{names, count};
  found = 0;
  if (!Storage.visitDirectoryChecked(
          directory,
          [](const char* entry, bool, void* raw) {
            auto& state = *static_cast<Scan*>(raw);
            if (++state.entries > 262144) return false;
            for (size_t i = 0; i < state.count; ++i)
              if (!strcasecmp(entry, state.names[i])) state.matches |= 1u << i;
            return true;
          },
          &scan))
    return false;
  found = scan.matches;
  return true;
#else
  return Storage.findAsciiLongNamesChecked(directory, names, count, found, 262144);
#endif
}
// Check the small active-transaction namespace without scanning saved clippings.
inline bool findTransaction(const std::string& base, uint8_t& found, bool& directoryPresent) {
  found = 0;
  directoryPresent = false;
  const auto slash = base.rfind('/');
  if (slash == std::string::npos) return false;
  const char* name = base.c_str() + slash + 1;
  uint8_t rootMatch = 0;
  // The checked raw lookup uses stack storage and normally reads only the
  // small directory of active or interrupted transactions.
  if (!findNames(ROOT, &name, 1, rootMatch)) return Storage.isPathDefinitelyAbsent(ROOT);
  if (!rootMatch) return true;
  const auto directory = transactionDir(base);
  HalFile child = Storage.open(directory.c_str(), O_RDONLY);
  if (!child || !child.isDirectory() || !child.close()) return false;
  directoryPresent = true;
  struct Entries {
    uint8_t mask = 0;
    bool invalid = false;
  } entries;
  const bool scanned = Storage.visitDirectoryChecked(
      directory.c_str(),
      [](const char* entry, bool isDir, void* raw) {
        auto& e = *static_cast<Entries*>(raw);
        if (isDir) {
          e.invalid = true;
          return false;
        }
        for (size_t i = 5; i < 8; ++i) {
          if (!strcasecmp(entry, PEERS[i] + 1)) {
            const uint8_t bit = 1u << i;
            if (e.mask & bit) {
              e.invalid = true;
              return false;
            }
            e.mask |= bit;
            return true;
          }
        }
        e.invalid = true;
        return false;
      },
      &entries);
  if (!scanned || entries.invalid) return false;
  found = entries.mask;
  return true;
}
// Used only for an actual save or recovery; the warm-open fast path above does
// not enumerate the global collection of saved clipping files.
inline bool findPeers(const std::string& base, uint8_t& found) {
  const auto slash = base.rfind('/');
  if (slash == std::string::npos || slash == 0) return false;
  const auto directory = base.substr(0, slash);
  const char* leaf = base.c_str() + slash + 1;
  char names[5][64];
  const char* pointers[5];
  for (size_t i = 0; i < 5; ++i) {
    const int size = snprintf(names[i], sizeof(names[i]), "%s%s", leaf, PEERS[i]);
    if (size < 0 || size >= static_cast<int>(sizeof(names[i]))) return false;
    pointers[i] = names[i];
  }
  uint8_t clips = 0, transaction = 0;
  bool present = false;
  if (!findNames(directory.c_str(), pointers, 5, clips) || !findTransaction(base, transaction, present)) return false;
  found = clips | transaction;
  return true;
}
inline State identity(const std::string& path, Identity& id) {
  HalFile f = Storage.open(path.c_str(), O_RDONLY);
  if (!f) return Storage.isPathDefinitelyAbsent(path) ? State::Missing : State::Unavailable;
  if (f.isDirectory() || f.fileSize64() > INT32_MAX) {
    f.close();
    return State::Unavailable;
  }
  id.size = uint32_t(f.size());
  id.cluster = f.firstCluster();
  id.crc = 0;
  if (id.cluster < 2) {
    f.close();
    return State::Unavailable;
  }
  uint8_t bytes[256];
  uint32_t remaining = id.size;
  while (remaining) {
    const size_t n = std::min<size_t>(remaining, sizeof(bytes));
    const int got = f.read(bytes, n);
    if (got <= 0 || size_t(got) > n) {
      f.close();
      return State::Unavailable;
    }
    id.crc = esp_rom_crc32_le(id.crc, bytes, got);
    remaining -= uint32_t(got);
  }
  return f.close() ? State::Valid : State::Unavailable;
}
inline bool same(const Identity& a, const Identity& b) {
  return a.cluster == b.cluster && a.size == b.size && a.crc == b.crc;
}
inline bool tokenMatches(const std::string& path, const Token& token) {
  HalFile f = Storage.open(path.c_str(), O_RDONLY);
  uint8_t bytes[17];
  if (!f || f.isDirectory() || f.read(bytes, sizeof(bytes)) != sizeof(bytes)) return false;
  const bool valid = bytes[0] == VERSION && !memcmp(bytes + 1, token.data(), token.size());
  return f.close() && valid;
}
inline State readIntent(const std::string& base, const std::string& book, Intent& out) {
  const auto path = peerPath(base, 5);
  HalFile f = Storage.open(path.c_str(), O_RDONLY);
  if (!f) return Storage.isPathDefinitelyAbsent(path) ? State::Missing : State::Unavailable;
  uint8_t h[PREFIX];
  if (book.empty() || book.size() > MAX_PATH || f.isDirectory() || f.read(h, sizeof(h)) != sizeof(h) ||
      memcmp(h, MAGIC, 4) || h[20] > 3 || (size_t(h[33]) | size_t(h[34]) << 8) != book.size()) {
    f.close();
    return State::Unavailable;
  }
  memcpy(out.token.data(), h + 4, 16);
  out.hadOld = h[20] & 1;
  out.ownsDirectory = h[20] & 2;
  out.old.cluster = get32(h + 21);
  out.old.size = get32(h + 25);
  out.old.crc = get32(h + 29);
  if (std::all_of(out.token.begin(), out.token.end(), [](uint8_t x) { return x == 0; }) ||
      (out.hadOld ? out.old.cluster < 2 : (out.old.cluster || out.old.size || out.old.crc))) {
    f.close();
    return State::Unavailable;
  }
  const size_t baseSize = PREFIX + book.size() + 4, size = f.size();
  if (size != baseSize && size != baseSize + 16) {
    f.close();
    return State::Unavailable;
  }
  uint32_t crc = esp_rom_crc32_le(0, h, sizeof(h));
  uint8_t bytes[64];
  for (size_t pos = 0; pos < book.size();) {
    const size_t n = std::min(sizeof(bytes), book.size() - pos);
    if (f.read(bytes, n) != int(n) || memcmp(bytes, book.data() + pos, n)) {
      f.close();
      return State::Unavailable;
    }
    crc = esp_rom_crc32_le(crc, bytes, n);
    pos += n;
  }
  uint8_t tail[16];
  if (f.read(tail, 4) != 4 || get32(tail) != crc) {
    f.close();
    return State::Unavailable;
  }
  out.ready = size != baseSize;
  if (out.ready) {
    if (f.read(tail, 16) != 16 || memcmp(tail, READY, 4) || get32(tail + 12) != esp_rom_crc32_le(crc, tail, 12)) {
      f.close();
      return State::Unavailable;
    }
    out.size = get32(tail + 4);
    out.crc = get32(tail + 8);
  }
  return f.close() ? State::Valid : State::Unavailable;
}
// Check the known clipping sidecars for same-start aliases before freeing a
// transaction file. Distinct FAT chains may still share later clusters.
inline bool independentTargets(const std::string& base, uint8_t targets) {
  uint8_t found = 0;
  if (!findPeers(base, found) || (targets & found) != targets) return false;
  uint32_t clusters[8]{};
  for (size_t i = 0; i < 8; ++i) {
    if (!(found & (1u << i))) continue;
    HalFile file = Storage.open((peerPath(base, i)).c_str(), O_RDONLY);
    if (!file || file.isDirectory()) return false;
    clusters[i] = file.firstCluster();
    const auto size = file.fileSize64();
    if (!file.close() || clusters[i] == 1 || (!clusters[i] && size)) return false;
  }
  for (size_t i = 0; i < 8; ++i) {
    if (!(targets & (1u << i)) || !clusters[i]) continue;
    for (size_t j = 0; j < 8; ++j)
      if (i != j && (found & (1u << j)) && clusters[i] == clusters[j]) return false;
  }
  return true;
}
inline bool independent(const std::string& base, const std::string& path) {
  for (size_t i = 0; i < 8; ++i)
    if (path == peerPath(base, i)) return independentTargets(base, 1u << i);
  return false;
}
inline bool removeOwned(const std::string& base, const std::string& path) {
  return independent(base, path) && Storage.remove(path.c_str());
}
inline bool recover(const std::string& base, const std::string& book) {
  uint8_t found = 0;
  bool directoryPresent = false;
  if (!findTransaction(base, found, directoryPresent)) return false;
  if (!(found & (1u << 5))) return !(found & TRANSACTION_BITS);
  Intent intent;
  const auto state = readIntent(base, book, intent);
  if (state != State::Valid) return false;
  const auto stage = peerPath(base, 6), previous = peerPath(base, 7), receipt = peerPath(base, 5);
  Identity live{}, old{}, staged{};
  const auto l = identity(base, live), p = identity(previous, old), s = identity(stage, staged);
  if (l == State::Unavailable || p == State::Unavailable || s == State::Unavailable) return false;
  const bool liveOld = l == State::Valid && intent.hadOld && same(live, intent.old);
  const bool previousOld = p == State::Valid && intent.hadOld && same(old, intent.old);
  const bool liveNew = l == State::Valid && intent.ready && live.size == intent.size && live.crc == intent.crc &&
                       tokenMatches(base, intent.token);
  const bool stageOurs = s == State::Valid && tokenMatches(stage, intent.token);
  if ((l == State::Valid && !liveOld && !liveNew) || (p == State::Valid && !previousOld) ||
      (s == State::Valid && !stageOurs) || (liveOld && previousOld) || (liveNew && stageOurs))
    return false;
  if (liveNew) {
    if (intent.hadOld && !previousOld && p != State::Missing) return false;
    if (!intent.hadOld && p != State::Missing) return false;
    if (previousOld && !removeOwned(base, previous)) return false;
  } else {
    if (intent.hadOld) {
      if (!liveOld && !(l == State::Missing && previousOld && Storage.rename(previous.c_str(), base.c_str())))
        return false;
      if (liveOld && p != State::Missing) return false;
    } else if (l != State::Missing || p != State::Missing)
      return false;
    if (stageOurs && !removeOwned(base, stage)) return false;
  }
  if (!removeOwned(base, receipt)) return false;
  if (intent.ownsDirectory) Storage.rmdir(transactionDir(base).c_str());
  return true;
}
inline bool begin(const std::string& base, const std::string& book, Token& token) {
  if (book.empty() || book.size() > MAX_PATH || book.find('\0') != std::string::npos) return false;
  const auto root = transactionRoot(base);
  if (!Storage.exists(root.c_str()) && !Storage.mkdir(root.c_str(), false)) return false;
  uint8_t transaction = 0;
  bool present = false;
  if (!findTransaction(base, transaction, present) || transaction) return false;
  const bool ownsDirectory = !present;
  if (ownsDirectory && !Storage.mkdir(transactionDir(base).c_str(), false)) return false;
  uint8_t found = 0;
  if (!findPeers(base, found) || (found & TRANSACTION_BITS)) return false;
  Identity old{};
  const auto state = (found & 1u) ? identity(base, old) : State::Missing;
  if (state == State::Unavailable || (state == State::Valid && !independentTargets(base, 1u))) return false;
  esp_fill_random(token.data(), token.size());
  if (std::all_of(token.begin(), token.end(), [](uint8_t x) { return x == 0; }) ||
      (state == State::Valid && tokenMatches(base, token)))
    return false;
  uint8_t h[PREFIX]{};
  memcpy(h, MAGIC, 4);
  memcpy(h + 4, token.data(), 16);
  h[20] = (state == State::Valid ? 1 : 0) | (ownsDirectory ? 2 : 0);
  put32(h + 21, old.cluster);
  put32(h + 25, old.size);
  put32(h + 29, old.crc);
  h[33] = uint8_t(book.size());
  h[34] = uint8_t(book.size() >> 8);
  uint32_t crc = esp_rom_crc32_le(0, h, sizeof(h));
  crc = esp_rom_crc32_le(crc, reinterpret_cast<const uint8_t*>(book.data()), book.size());
  uint8_t tail[4];
  put32(tail, crc);
  const auto path = peerPath(base, 5);
  HalFile f = Storage.open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL);
  if (!f) return false;
  const bool written = f.write(h, sizeof(h)) == sizeof(h) && f.write(book.data(), book.size()) == book.size() &&
                       f.write(tail, 4) == 4 && f.sync();
  const bool closed = f.close();
  // In this uninterrupted call the receipt was exclusively created by us.
  // After a crash a torn receipt is retained because that proof is gone.
  if (!written || !closed) {
    removeOwned(base, path);
    return false;
  }
  return true;
}
inline bool publish(const std::string& base, const std::string& book, const Token& token) {
  Intent intent;
  if (readIntent(base, book, intent) != State::Valid || intent.ready || intent.token != token) return false;
  Identity staged{}, live{};
  if (identity(peerPath(base, 6), staged) != State::Valid || !tokenMatches(peerPath(base, 6), token)) return false;
  const auto l = identity(base, live);
  if (intent.hadOld ? (l != State::Valid || !same(live, intent.old)) : l != State::Missing) return false;
  const uint8_t targets = (1u << 5) | (1u << 6) | (intent.hadOld ? 1u : 0u);
  if (!independentTargets(base, targets)) return false;
  // The checked path/old record CRC binds the ready stamp to this receipt.
  const auto path = peerPath(base, 5);
  HalFile f = Storage.open(path.c_str(), O_RDWR);
  if (!f || !f.seek(f.size() - 4)) return false;
  uint8_t previous[4];
  if (f.read(previous, 4) != 4) return false;
  uint8_t ready[16];
  memcpy(ready, READY, 4);
  put32(ready + 4, staged.size);
  put32(ready + 8, staged.crc);
  put32(ready + 12, esp_rom_crc32_le(get32(previous), ready, 12));
  const bool written = f.write(ready, sizeof(ready)) == sizeof(ready) && f.sync();
  const bool closed = f.close();
  if (!written || !closed) return false;
  if (intent.hadOld && !Storage.rename(base.c_str(), (peerPath(base, 7)).c_str())) return false;
  if (!Storage.rename((peerPath(base, 6)).c_str(), base.c_str())) return false;
  // The same storage lock covers the verified stage, ready stamp and both
  // renames. Avoid hashing both complete files again on the ordinary path.
  if (intent.hadOld && !removeOwned(base, peerPath(base, 7))) return false;
  if (!removeOwned(base, peerPath(base, 5))) return false;
  if (intent.ownsDirectory) Storage.rmdir(transactionDir(base).c_str());
  return true;
}
}  // namespace clippingTransaction
