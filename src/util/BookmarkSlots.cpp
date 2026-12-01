#include "BookmarkSlots.h"

#include <HalStorage.h>
#include <Logging.h>
#include <esp_random.h>
#include <esp_rom_crc.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

#include "BookmarkUtil.h"

namespace bookmarkSlots {
namespace {
constexpr uint8_t MARKER_MAGIC[] = {'B', 'K', 'M', '1'};
constexpr uint8_t SLOT_MAGIC[] = {'B', 'K', 'S', '2'};
constexpr uint8_t PENDING_MAGIC[] = {'B', 'K', 'P', '2'};
constexpr size_t TOKEN_SIZE = 16;
constexpr size_t MARKER_PREFIX = 4 + TOKEN_SIZE + 2;
constexpr size_t MAX_BOOK_PATH_BYTES = 768;
constexpr size_t SLOT_PREFIX = 4 + TOKEN_SIZE + 4 + 4;
constexpr size_t SLOT_HEADER = SLOT_PREFIX + 8;
constexpr const char* MARKER_SUFFIX = ".owner";
constexpr const char* SLOT_SUFFIXES[] = {".0", ".1"};
using Token = std::array<uint8_t, TOKEN_SIZE>;
using Header = std::array<uint8_t, SLOT_HEADER>;
enum class State { Missing, Valid, Pending, Unavailable };
struct Slot {
  State state = State::Missing;
  uint32_t sequence = 0;
  uint32_t length = 0;
};

uint32_t read32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
void put32(uint8_t* p, uint32_t value) {
  for (size_t i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
}

State absentOrUnavailable(const std::string& path) {
  return Storage.isPathDefinitelyAbsent(path) ? State::Missing : State::Unavailable;
}
State readMarker(const std::string& path, const std::string& bookPath, Token& token) {
  if (bookPath.empty() || bookPath.size() > MAX_BOOK_PATH_BYTES || bookPath.find('\0') != std::string::npos)
    return State::Unavailable;
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return absentOrUnavailable(path);
  std::array<uint8_t, MARKER_PREFIX> header{};
  if (file.isDirectory() || file.size() != header.size() + bookPath.size() + 4 ||
      file.read(header.data(), header.size()) != static_cast<int>(header.size()) ||
      memcmp(header.data(), MARKER_MAGIC, sizeof(MARKER_MAGIC))) return State::Unavailable;
  const size_t pathLength = header[4 + TOKEN_SIZE] | (static_cast<size_t>(header[5 + TOKEN_SIZE]) << 8);
  if (pathLength != bookPath.size()) return State::Unavailable;
  bool nonzero = false;
  for (size_t i = 0; i < token.size(); ++i) nonzero |= (token[i] = header[4 + i]) != 0;
  if (!nonzero) return State::Unavailable;
  uint32_t crc = esp_rom_crc32_le(0, header.data(), header.size());
  uint8_t bytes[64];
  for (size_t offset = 0; offset < pathLength;) {
    const size_t count = std::min(sizeof(bytes), pathLength - offset);
    if (file.read(bytes, count) != static_cast<int>(count) || memcmp(bytes, bookPath.data() + offset, count))
      return State::Unavailable;
    crc = esp_rom_crc32_le(crc, bytes, static_cast<uint32_t>(count));
    offset += count;
  }
  uint8_t stored[4];
  if (file.read(stored, sizeof(stored)) != sizeof(stored) || !file.close() || read32(stored) != crc)
    return State::Unavailable;
  return State::Valid;
}
State readSlot(const std::string& path, const Token& token, Slot& out) {
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return absentOrUnavailable(path);
  Header header{};
  if (file.isDirectory() || file.size() < header.size() ||
      file.read(header.data(), header.size()) != static_cast<int>(header.size())) return State::Unavailable;
  const bool pending = !memcmp(header.data(), PENDING_MAGIC, sizeof(PENDING_MAGIC));
  if ((!pending && memcmp(header.data(), SLOT_MAGIC, sizeof(SLOT_MAGIC))) ||
      memcmp(header.data() + 4, token.data(), token.size()) ||
      read32(header.data() + SLOT_PREFIX) != esp_rom_crc32_le(0, header.data() + 4, SLOT_PREFIX - 4))
    return State::Unavailable;
  out.sequence = read32(header.data() + 4 + TOKEN_SIZE);
  out.length = read32(header.data() + 4 + TOKEN_SIZE + 4);
  const uint64_t end = header.size() + uint64_t(out.length);
  if (out.length > MAX_JSON_BYTES || static_cast<uint64_t>(file.size()) > end) return State::Unavailable;
  if (pending) return file.close() ? State::Pending : State::Unavailable;
  if (static_cast<uint64_t>(file.size()) != end) return State::Unavailable;
  uint32_t crc = esp_rom_crc32_le(0, header.data(), SLOT_PREFIX);
  uint8_t buffer[256];
  size_t remaining = out.length;
  while (remaining) {
    const size_t count = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
    const int got = file.read(buffer, count);
    if (got <= 0 || static_cast<size_t>(got) > count) return State::Unavailable;
    crc = esp_rom_crc32_le(crc, buffer, static_cast<uint32_t>(got));
    remaining -= static_cast<size_t>(got);
  }
  if (!file.close() || crc != read32(header.data() + SLOT_PREFIX + 4)) return State::Unavailable;
  return State::Valid;
}

bool inspect(const std::string& base, const std::string& bookPath, Token& token, Slot (&slots)[2], int& newest,
             bool& hasMarker, bool allowWarning, bool& warning) {
  // Unknown artifacts may coexist with a verified old slot. Reads can return
  // that slot with a warning; publication must refuse and preserve artifacts.
  warning = !Storage.isPathDefinitelyAbsent(base + ".tmp") || !Storage.isPathDefinitelyAbsent(base + ".bak");
  if (warning && !allowWarning) return false;
  const auto marker = readMarker(base + MARKER_SUFFIX, bookPath, token);
  if (marker == State::Unavailable) return false;
  hasMarker = marker == State::Valid;
  if (!hasMarker) {
    if (warning) return false;
    return Storage.isPathDefinitelyAbsent(base + SLOT_SUFFIXES[0]) &&
           Storage.isPathDefinitelyAbsent(base + SLOT_SUFFIXES[1]);
  }
  newest = -1;
  for (int i = 0; i < 2; ++i) {
    slots[i].state = readSlot(base + SLOT_SUFFIXES[i], token, slots[i]);
    if (slots[i].state == State::Unavailable) {
      if (!allowWarning) return false;
      warning = true;
      continue;
    }
    if (slots[i].state != State::Valid) continue;
    if (newest < 0) { newest = i; continue; }
    const uint32_t delta = slots[i].sequence - slots[newest].sequence;
    if (delta == 0 || delta == 0x80000000U) return false;
    if (delta < 0x80000000U) newest = i;
  }
  return newest >= 0 || !warning;
}

bool differentFiles(const std::string& first, const std::string& second) {
  HalFile a = Storage.open(first.c_str(), O_RDONLY);
  if (!a || a.isDirectory()) return false;
  const uint32_t clusterA = a.firstCluster();
  if (!a.close() || !clusterA) return false;
  HalFile b = Storage.open(second.c_str(), O_RDONLY);
  if (!b || b.isDirectory()) return false;
  const uint32_t clusterB = b.firstCluster();
  return b.close() && clusterB && clusterA != clusterB;
}

// A checked pending header contains the marker token and immutable fields.
// Delete only after proving its clusters differ from every retained peer.
bool retirePending(const std::string& base, const std::string& bookPath, int newest, int index) {
  const auto path = base + SLOT_SUFFIXES[index];
  if (!differentFiles(path, base + MARKER_SUFFIX)) return false;
  const auto peer = base + SLOT_SUFFIXES[1 - index];
  if (!Storage.isPathDefinitelyAbsent(peer) && !differentFiles(path, peer)) return false;
  if (newest >= 0 && newest != 1 - index) return false;
  if (!Storage.isPathDefinitelyAbsent(base) && !differentFiles(path, base)) return false;
  const std::string legacyDir = "/.crosspoint/bookmarks";
  if (!Storage.isPathDefinitelyAbsent(legacyDir)) {
    const auto legacy = BookmarkUtil::getBookmarkPath(bookPath);
    for (const char* suffix : {"", ".tmp", ".bak", ".owner", ".0", ".1"}) {
      const auto recovery = legacy + suffix;
      if (!Storage.isPathDefinitelyAbsent(recovery) && !differentFiles(path, recovery)) return false;
    }
  }
  return Storage.remove(path.c_str());
}

bool writeMarker(const std::string& path, const std::string& bookPath, const Token& token) {
  if (bookPath.empty() || bookPath.size() > MAX_BOOK_PATH_BYTES || bookPath.find('\0') != std::string::npos ||
      !Storage.isPathDefinitelyAbsent(path)) return false;
  std::array<uint8_t, MARKER_PREFIX> header{};
  memcpy(header.data(), MARKER_MAGIC, sizeof(MARKER_MAGIC));
  memcpy(header.data() + 4, token.data(), token.size());
  header[4 + TOKEN_SIZE] = static_cast<uint8_t>(bookPath.size());
  header[5 + TOKEN_SIZE] = static_cast<uint8_t>(bookPath.size() >> 8);
  uint32_t crc = esp_rom_crc32_le(0, header.data(), header.size());
  crc = esp_rom_crc32_le(crc, reinterpret_cast<const uint8_t*>(bookPath.data()), bookPath.size());
  uint8_t stored[4];
  put32(stored, crc);
  HalFile file = Storage.open(path.c_str(), O_RDWR | O_CREAT | O_EXCL);
  if (!file) return false;
  const bool written = file.write(header.data(), header.size()) == header.size() &&
                       file.write(reinterpret_cast<const uint8_t*>(bookPath.data()), bookPath.size()) == bookPath.size() &&
                       file.write(stored, sizeof(stored)) == sizeof(stored) && file.sync();
  const bool closed = file.close();
  // A failed or interrupted marker is retained; its ownership is uncertain.
  return written && closed;
}

bool createMarker(const std::string& path, const std::string& bookPath, Token& token) {
  esp_fill_random(token.data(), token.size());
  bool nonzero = false;
  for (auto byte : token) nonzero |= byte != 0;
  return nonzero && writeMarker(path, bookPath, token);
}
}  // namespace

ReadResult open(const std::string& basePath, const std::string& bookPath, HalFile& out, size_t& size,
                bool repairPending) {
  HalStorage::ExclusiveStorage lock;
  Token token{};
  Slot slots[2];
  int newest = -1;
  bool hasMarker = false, warning = false;
  if (!inspect(basePath, bookPath, token, slots, newest, hasMarker, true, warning)) return ReadResult::Unavailable;
  bool recovered = false;
  for (int i = 0; i < 2; ++i) {
    if (slots[i].state != State::Pending) continue;
    if (warning || !repairPending || !retirePending(basePath, bookPath, newest, i)) warning = true;
    else recovered = true;
  }
  if (newest < 0) return warning ? ReadResult::Unavailable : ReadResult::Missing;
  const auto path = basePath + SLOT_SUFFIXES[newest];
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file || !file.seek(SLOT_HEADER)) return ReadResult::Unavailable;
  size = slots[newest].length;
  out = std::move(file);
  return warning ? ReadResult::LoadedWithWarning : recovered ? ReadResult::Recovered : ReadResult::Loaded;
}

bool write(const std::string& basePath, const std::string& bookPath, size_t size, WritePayload writer, void* context) {
  if (!writer || !size || size > MAX_JSON_BYTES) return false;
  HalStorage::ExclusiveStorage lock;
  Token token{};
  Slot slots[2];
  int newest = -1;
  bool hasMarker = false, warning = false;
  if (!inspect(basePath, bookPath, token, slots, newest, hasMarker, false, warning)) return false;
  for (int i = 0; i < 2; ++i) {
    if (slots[i].state != State::Pending) continue;
    if (!retirePending(basePath, bookPath, newest, i)) return false;
    slots[i].state = State::Missing;
  }
  if (!hasMarker && !createMarker(basePath + MARKER_SUFFIX, bookPath, token)) return false;
  const int target = newest < 0 ? 0 : 1 - newest;
  const auto path = basePath + SLOT_SUFFIXES[target];
  if (slots[target].state == State::Valid) {
    const auto marker = basePath + MARKER_SUFFIX;
    if (newest < 0 || !differentFiles(path, basePath + SLOT_SUFFIXES[newest]) || !differentFiles(path, marker))
      return false;
    if (!Storage.isPathDefinitelyAbsent(basePath) && !differentFiles(path, basePath)) return false;
    const std::string legacyDir = "/.crosspoint/bookmarks";
    if (!Storage.isPathDefinitelyAbsent(legacyDir)) {
      const auto legacy = BookmarkUtil::getBookmarkPath(bookPath);
      for (const char* suffix : {"", ".tmp", ".bak", ".owner", ".0", ".1"}) {
        const auto recovery = legacy + suffix;
        if (!Storage.isPathDefinitelyAbsent(recovery) && !differentFiles(path, recovery)) return false;
      }
    }
    if (!Storage.remove(path.c_str())) return false;
  } else if (!Storage.isPathDefinitelyAbsent(path)) {
    return false;
  }
  Header header{};
  memcpy(header.data(), PENDING_MAGIC, sizeof(PENDING_MAGIC));
  memcpy(header.data() + 4, token.data(), token.size());
  put32(header.data() + 4 + TOKEN_SIZE, newest < 0 ? 1 : slots[newest].sequence + 1);
  put32(header.data() + 4 + TOKEN_SIZE + 4, static_cast<uint32_t>(size));
  put32(header.data() + SLOT_PREFIX, esp_rom_crc32_le(0, header.data() + 4, SLOT_PREFIX - 4));
  // The payload CRC is computed with the final magic, which is stamped last.
  uint32_t crc = esp_rom_crc32_le(0, SLOT_MAGIC, sizeof(SLOT_MAGIC));
  crc = esp_rom_crc32_le(crc, header.data() + 4, SLOT_PREFIX - 4);
  HalFile file = Storage.open(path.c_str(), O_RDWR | O_CREAT | O_EXCL);
  if (!file) return false;
  uint8_t stored[4];
  bool written = file.write(header.data(), header.size()) == header.size() && file.sync() &&
                 writer(context, file, crc) &&
                 static_cast<uint64_t>(file.position()) == SLOT_HEADER + uint64_t(size);
  put32(stored, crc);
  written = written && file.seek(SLOT_PREFIX + 4) && file.write(stored, sizeof(stored)) == sizeof(stored) && file.sync() &&
            file.seek(0) && file.write(SLOT_MAGIC, sizeof(SLOT_MAGIC)) == sizeof(SLOT_MAGIC) && file.sync();
  const bool closed = file.close();
  // A complete checked pending header permits safe retirement on restart.
  // An incomplete or unrecognized header is retained and reported read-only.
  return written && closed;
}
bool stageReboundOwner(const std::string& sourceOwner, const std::string& oldBookPath,
                       const std::string& newBookPath, const std::string& stagedOwner) {
  HalStorage::ExclusiveStorage lock;
  Token token{};
  return readMarker(sourceOwner, oldBookPath, token) == State::Valid && writeMarker(stagedOwner, newBookPath, token);
}
}  // namespace bookmarkSlots
