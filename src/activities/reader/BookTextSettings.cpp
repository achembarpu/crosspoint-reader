#include "BookTextSettings.h"

#include <HalStorage.h>
#include <esp_rom_crc.h>

#include <array>
#include <cstring>

namespace {
constexpr const char* SLOT_NAMES[] = {"/reader-text.0", "/reader-text.1"};
constexpr std::array<uint8_t, 4> MAGIC = {'B', 'T', 'X', '1'};

struct Field {
  uint8_t ReaderTextSettings::* member;
  uint8_t min;
  uint8_t max;
};

using Text = ReaderTextSettings;
constexpr Field FIELDS[] = {
    {&Text::fontFamily, 0, Text::FONT_FAMILY_COUNT - 1},
    {&Text::fontPointSize, 4, 72},
    {&Text::lineSpacing, 0, Text::LINE_COMPRESSION_COUNT - 1},
    {&Text::paragraphAlignment, 0, Text::PARAGRAPH_ALIGNMENT_COUNT - 1},
    {&Text::screenMargin, Text::SCREEN_MARGIN_MIN, Text::SCREEN_MARGIN_MAX},
    {&Text::wordSpacing, Text::WORD_SPACING_MIN, Text::WORD_SPACING_MAX},
    {&Text::characterSpacing, 0, Text::CHARACTER_SPACING_OFFSET * 2},
    {&Text::extraParagraphSpacing, 0, 1},
    {&Text::paragraphIndentSpaces, 0, 5},
    {&Text::hyphenationEnabled, 0, 1},
    {&Text::textAntiAliasing, 0, 1},
    {&Text::embeddedStyle, 0, 1},
    {&Text::focusReadingEnabled, 0, 1},
};

struct Record {
  std::array<uint8_t, 4> magic;
  uint8_t sequence[4];
  uint8_t enabled;
  uint8_t fields[std::size(FIELDS)];
  char family[sizeof(Text::sdFontFamilyName)];
  uint8_t checksum[4];
};
static_assert(sizeof(Record) == 58);

uint32_t readLe(const uint8_t* bytes) {
  return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
}

void writeLe(uint8_t* bytes, uint32_t value) {
  for (size_t i = 0; i < 4; ++i, value >>= 8) bytes[i] = static_cast<uint8_t>(value);
}

uint32_t checksum(const Record& record) {
  return esp_rom_crc32_le(0, reinterpret_cast<const uint8_t*>(&record), offsetof(Record, checksum));
}

enum class Slot { Empty, Valid, Unavailable };

Slot readRecord(const std::string& path, Record& record) {
  auto file = Storage.open(path.c_str());
  if (!file) return Storage.isPathDefinitelyAbsent(path) ? Slot::Empty : Slot::Unavailable;
  if (file.isDirectory() || file.size() > sizeof(record)) return Slot::Unavailable;
  if (file.size() < sizeof(record)) return file.close() ? Slot::Empty : Slot::Unavailable;
  const bool read = file.read(&record, sizeof(record)) == sizeof(record);
  if (!file.close() || !read) return Slot::Unavailable;
  if (readLe(record.checksum) != checksum(record)) return Slot::Empty;
  if (record.magic != MAGIC || record.enabled > 1 || !std::memchr(record.family, '\0', sizeof(record.family)))
    return Slot::Unavailable;
  for (size_t i = 0; i < std::size(FIELDS); ++i) {
    if (record.fields[i] < FIELDS[i].min || record.fields[i] > FIELDS[i].max) return Slot::Unavailable;
  }
  return Slot::Valid;
}

// -2 means an unreadable peer that might contain the newest record.
// -1 means no committed profile exists. Otherwise return the newest slot.
int newestRecord(const std::string& cachePath, Record (&records)[2]) {
  const auto left = readRecord(cachePath + SLOT_NAMES[0], records[0]);
  const auto right = readRecord(cachePath + SLOT_NAMES[1], records[1]);
  if (left == Slot::Unavailable || right == Slot::Unavailable) return -2;
  if (left != Slot::Valid) return right == Slot::Valid ? 1 : -1;
  if (right != Slot::Valid) return 0;
  return static_cast<int32_t>(readLe(records[1].sequence) - readLe(records[0].sequence)) > 0 ? 1 : 0;
}
}  // namespace

bool BookTextSettings::load(const std::string& cachePath) {
  HalStorage::ExclusiveStorage storage;
  Record records[2]{};
  const int slot = newestRecord(cachePath, records);
  if (slot < 0) return slot == -1;
  const auto& record = records[slot];
  for (size_t i = 0; i < std::size(FIELDS); ++i) values.*(FIELDS[i].member) = record.fields[i];
  std::memcpy(values.sdFontFamilyName, record.family, sizeof(record.family));
  enabled = record.enabled != 0;
  saved = true;
  return true;
}

bool BookTextSettings::save(const std::string& cachePath) const {
  HalStorage::ExclusiveStorage storage;
  Record records[2]{};
  const int current = newestRecord(cachePath, records);
  if (current < -1) return false;
  const int next = current == 0 ? 1 : 0;
  auto& record = records[next];
  record.magic = MAGIC;
  writeLe(record.sequence, current < 0 ? 1 : readLe(records[current].sequence) + 1);
  record.enabled = enabled;
  for (size_t i = 0; i < std::size(FIELDS); ++i) record.fields[i] = values.*(FIELDS[i].member);
  std::memcpy(record.family, values.sdFontFamilyName, sizeof(record.family));
  writeLe(record.checksum, checksum(record));

  const auto path = cachePath + SLOT_NAMES[next];
  auto file = Storage.open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return false;
  const bool written = file.write(&record, sizeof(record)) == sizeof(record) && file.sync();
  return file.close() && written;
}
