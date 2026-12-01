#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <unistd.h>
#include <string>
#include <vector>

#include "BookCacheDerived.h"
// Match Arduino.h so function-like macro collisions fail in the host build.
#define word(...) makeWord(__VA_ARGS__)
#include "CheckedDirectory.h"
#undef word
#include "SimulatorFileIdentity.h"

using Block = std::vector<uint8_t>;
struct Entry {
  std::string name;
  bool directory = false, valid = true, closeOk = true, nameOk = true;
  explicit operator bool() const { return valid; }
  size_t getName(char* out, size_t size) const {
    if (!nameOk || name.size() >= size) return 0;
    std::memcpy(out, name.c_str(), name.size() + 1);
    return name.size();
  }
  bool isDirectory() const { return directory; }
  bool close() { return closeOk; }
  uint32_t firstCluster() const { return 73; }
  uint64_t fileSize() const { return 29; }
};
struct Dir {
  std::vector<Block> blocks;
  std::vector<Entry> entries;
  size_t position = 0, index = 0;
  unsigned seeks = 0;
  bool readFails = false, seekFails = false, closeFails = false;
  bool close() { return !closeFails; }
  int failOnRead = -1;
  int reads = 0;
  bool seekSet(int n) {
    if (seekFails || n != 0) return false;
    ++seeks;
    position = index = 0;
    return true;
  }
  int read(void* out, size_t n) {
    if (readFails || reads++ == failOnRead) return -1;
    if (position == blocks.size()) return 0;
    std::memcpy(out, blocks[position++].data(), n);
    return static_cast<int>(n);
  }
  Entry openNextFile() { return index < entries.size() ? entries[index++] : Entry{"", false, false}; }
};
Block fat(const char* name, uint8_t attr = 0x20) {
  Block b(32);
  std::memset(b.data(), ' ', 11);
  std::memcpy(b.data(), name, std::strlen(name));
  b[11] = attr;
  return b;
}
std::vector<Block> longFat(const std::string& value) {
  Block shortEntry = fat("CSSRUL~1CAC");
  const uint8_t checksum = checked_directory::fatChecksum(shortEntry.data());
  constexpr uint8_t positions[] = {1,3,5,7,9,14,16,18,20,22,24,28,30};
  const size_t parts = (value.size() + 12) / 13;
  std::vector<Block> result;
  for (size_t ordinal = parts; ordinal; --ordinal) {
    Block entry(32, 0xff);
    entry[0] = ordinal | (ordinal == parts ? 0x40 : 0);
    entry[11] = 0x0f; entry[13] = checksum;
    for (size_t j = 0; j < 13; ++j) {
      const size_t index = (ordinal - 1) * 13 + j;
      uint16_t c = index < value.size() ? static_cast<uint8_t>(value[index]) : index == value.size() ? 0 : 0xffff;
      entry[positions[j]] = c & 0xff; entry[positions[j] + 1] = c >> 8;
    }
    result.push_back(entry);
  }
  result.push_back(shortEntry);
  return result;
}
std::vector<Block> longExfat(const std::string& value) {
  Block primary(32), stream(32);
  const size_t parts = (value.size() + 14) / 15;
  primary[0] = 0x85; primary[1] = 1 + parts;
  stream[0] = 0xc0; stream[3] = value.size();
  std::vector<Block> result{primary, stream};
  for (size_t part = 0; part < parts; ++part) {
    Block name(32); name[0] = 0xc1;
    for (size_t j = 0; j < 15 && part*15+j < value.size(); ++j) name[2+2*j] = value[part*15+j];
    result.push_back(name);
  }
  uint16_t sum = checked_directory::exfatChecksum(0, result[0].data(), true);
  for (size_t i = 1; i < result.size(); ++i) sum = checked_directory::exfatChecksum(sum, result[i].data(), false);
  result[0][2] = sum & 0xff; result[0][3] = sum >> 8;
  return result;
}
std::vector<Block> exfat() {
  Block primary(32), stream(32), name(32);
  primary[0] = 0x85;
  primary[1] = 2;
  stream[0] = 0xc0;
  stream[3] = 4;
  name[0] = 0xc1;
  uint16_t sum = checked_directory::exfatChecksum(0, primary.data(), true);
  sum = checked_directory::exfatChecksum(sum, stream.data(), false);
  sum = checked_directory::exfatChecksum(sum, name.data(), false);
  primary[2] = sum & 0xff;
  primary[3] = sum >> 8;
  return {primary, stream, name};
}
bool run(Dir& dir, int type, std::vector<std::string>& names) {
  char name[768];
  return checked_directory::visit(dir, type, name, sizeof(name), [&](const char* item, bool) {
    names.emplace_back(item);
    return true;
  });
}
int main() {
  using book_cache_derived::classify;
  using book_cache_derived::Kind;
  assert(classify("progress.bin", false) == Kind::Keep);
  assert(classify("progress.bin.tmp", false) == Kind::Keep);
  assert(classify("links.bin", false) == Kind::Keep);
  assert(classify("notes.txt", false) == Kind::Keep);
  assert(classify("img_4_2.PNG", false) == Kind::ImageFile);
  assert(classify("img_4_user.PNG", false) == Kind::Keep);
  assert(classify("thumb_240.bmp", false) == Kind::ImageFile);
  assert(classify("sections", true) == Kind::Directory);
  assert(classify("unknown", true) == Kind::Keep);
  Dir fatDir{{fat(".", 0x10), fat("..", 0x10), fat("BOOK    BIN"), fat("PROGRESSBIN")},
             {{"book.bin"}, {"progress.bin"}}};
  std::vector<std::string> names;
  assert(run(fatDir, 32, names) && names.size() == 2);
  Dir serviced{{fat("BOOK    BIN"), fat("SECOND  BIN")}, {{"book.bin"}, {"second.bin"}}};
  struct ServiceCounts {
    Dir& dir;
    unsigned raw = 0, names = 0;
  } counts{serviced};
  char servicedName[768];
  const checked_directory::Service service{[](void* p) {
                                             auto& c = *static_cast<ServiceCounts*>(p);
                                             if (c.dir.seeks == 1) ++c.raw;
                                             if (c.dir.seeks == 2) ++c.names;
                                           },
                                           &counts};
  assert(checked_directory::visit(
      serviced, 32, servicedName, sizeof(servicedName), [](const char*, bool) { return true; }, nullptr, nullptr, false,
      service));
  assert(counts.raw >= 2 && counts.names == 2);
  Dir metadata{{fat("BOOK    BIN"), fat("EMPTY   BIN")}, {}};
  metadata.blocks[0][26] = 73; metadata.blocks[0][28] = 29;
  metadata.blocks[1][26] = 75;
  unsigned visited = 0;
  assert(checked_directory::visitIdentities(metadata, 32, [&](bool directory, uint32_t cluster, uint64_t size) {
    assert(!directory && (cluster == 73 || cluster == 75));
    assert((cluster == 73 && size == 29) || (cluster == 75 && size == 0));
    ++visited; return true;
  }));
  assert(visited == 2 && metadata.seeks == 2);
  metadata.readFails = true;
  assert(!checked_directory::visitIdentities(metadata, 32, [](bool, uint32_t, uint64_t) { return true; }));
  Dir exIdentity{exfat(), {}};
  unsigned exVisited = 0;
  assert(checked_directory::visitIdentities(exIdentity, 64, [&](bool directory, uint32_t cluster, uint64_t size) {
    assert(!directory && cluster == 0 && size == 0); ++exVisited; return true;
  }));
  assert(exVisited == 1);
  exIdentity.blocks[2][2] = 1;
  assert(!checked_directory::visitIdentities(exIdentity, 64, [](bool, uint32_t, uint64_t) { return true; }));
  // A failure in the identity pass after successful directory validation
  // must not be accepted as end-of-directory.
  Dir secondPass{{fat("BOOK    BIN")}, {}};
  secondPass.failOnRead = 2;
  assert(!checked_directory::visitIdentities(secondPass, 32, [](bool, uint32_t, uint64_t) { return true; }));
  // FAT32 stores a full cluster in high and low words, including when size is zero.
  Dir allocatedEmpty{{fat("EMPTY   BIN")}, {}};
  allocatedEmpty.blocks[0][20] = 0x34; allocatedEmpty.blocks[0][21] = 0x12;
  allocatedEmpty.blocks[0][26] = 0x78; allocatedEmpty.blocks[0][27] = 0x56;
  assert(checked_directory::visitIdentities(allocatedEmpty, 32, [](bool, uint32_t cluster, uint64_t size) {
    return cluster == 0x12345678 && size == 0;
  }));
  Dir malformedFat16{{fat("EMPTY   BIN")}, {}};
  malformedFat16.blocks[0][20] = 1;
  assert(!checked_directory::visitIdentities(malformedFat16, 16, [](bool, uint32_t, uint64_t) { return true; }));
  Dir ex64{exfat(), {}};
  ex64.blocks[1][20] = 0x78; ex64.blocks[1][21] = 0x56;
  ex64.blocks[1][22] = 0x34; ex64.blocks[1][23] = 0x12;
  ex64.blocks[1][24] = 0x01; ex64.blocks[1][28] = 0x02;
  uint16_t exSum = checked_directory::exfatChecksum(0, ex64.blocks[0].data(), true);
  exSum = checked_directory::exfatChecksum(exSum, ex64.blocks[1].data(), false);
  exSum = checked_directory::exfatChecksum(exSum, ex64.blocks[2].data(), false);
  ex64.blocks[0][2] = exSum & 0xff; ex64.blocks[0][3] = exSum >> 8;
  assert(checked_directory::visitIdentities(ex64, 64, [](bool, uint32_t cluster, uint64_t size) {
    return cluster == 0x12345678 && size == 0x200000001ULL;
  }));
  const char* wanted[] = {"css_rules.cache.intent", "css_rules.cache.stage", "sections"};
  uint8_t matches = 0;
  Dir matchFat{longFat("CSS_rules.cache.intent"), {}};
  assert(checked_directory::findAsciiLongNames(matchFat, 32, wanted, 3, matches) && matches == 1);
  assert(matchFat.seeks == 1 && matchFat.reads == static_cast<int>(matchFat.blocks.size()) + 1);
  Dir prefixFat{longFat("css_rules.cac"), {}};
  assert(checked_directory::findAsciiLongNames(prefixFat, 32, wanted, 3, matches) && matches == 0);
  Dir shortFat{{fat("SECTIONS", 0x10)}, {}};
  assert(checked_directory::findAsciiLongNames(shortFat, 32, wanted, 3, matches) && matches == 4);
  matchFat.blocks[0][13] ^= 1;
  matches = 0xff;
  assert(!checked_directory::findAsciiLongNames(matchFat, 32, wanted, 3, matches));
  assert(matches == 0);
  Dir matchExfat{longExfat("css_rules.cache.stage"), {}};
  assert(checked_directory::findAsciiLongNames(matchExfat, 64, wanted, 3, matches) && matches == 2);
  matchExfat.blocks[2][2] ^= 1;
  matches = 0xff;
  assert(!checked_directory::findAsciiLongNames(matchExfat, 64, wanted, 3, matches));
  assert(matches == 0);
  // Previously matched entries are not returned if a later record is torn,
  // malformed, or unreadable; neither FAT nor exFAT can publish partial scans.
  Dir lateFat{longFat("css_rules.cache.intent"), {}};
  lateFat.blocks.push_back(Block(32));
  lateFat.blocks.back()[0] = 0x41; lateFat.blocks.back()[11] = 0x0f;
  matches = 0xff;
  assert(!checked_directory::findAsciiLongNames(lateFat, 32, wanted, 3, matches) && matches == 0);
  Dir shortRead{longFat("css_rules.cache.intent"), {}};
  shortRead.failOnRead = static_cast<int>(shortRead.blocks.size());
  matches = 0xff;
  assert(!checked_directory::findAsciiLongNames(shortRead, 32, wanted, 3, matches) && matches == 0);
  Dir lateEx{longExfat("css_rules.cache.stage"), {}};
  const auto damagedEx = longExfat("css_rules.cache.intent");
  lateEx.blocks.insert(lateEx.blocks.end(), damagedEx.begin(), damagedEx.end());
  lateEx.blocks.back()[2] ^= 1;
  matches = 0xff;
  assert(!checked_directory::findAsciiLongNames(lateEx, 64, wanted, 3, matches) && matches == 0);
  Dir failedClose{longFat("css_rules.cache.intent"), {}};
  failedClose.closeFails = true;
  matches = 0xff;
  assert(!checked_directory::findAsciiLongNamesAndClose(failedClose, 32, wanted, 3, matches) && matches == 0);
  Dir boundedNames{longFat("css_rules.cache.intent"), {}};
  matches = 0xff;
  assert(!checked_directory::findAsciiLongNames(boundedNames, 32, wanted, 3, matches, {}, 0) && matches == 0);
  const auto pattern = (std::filesystem::temp_directory_path() / "css-sim-identity-XXXXXX").string();
  std::vector<char> temporary(pattern.begin(), pattern.end());
  temporary.push_back(0);
  const char* dir = mkdtemp(temporary.data());
  assert(dir);
  const std::string a = std::string(dir) + "/a", b = std::string(dir) + "/b", hard = std::string(dir) + "/hard";
  FILE* f = std::fopen(a.c_str(), "wb"); assert(f && !std::fclose(f));
  f = std::fopen(b.c_str(), "wb"); assert(f && !std::fclose(f));
  assert(!link(a.c_str(), hard.c_str()));
  SimulatorFileIdentity idA, idB, idHard;
  assert(readSimulatorFileIdentity(a, idA) && readSimulatorFileIdentity(b, idB) &&
         readSimulatorFileIdentity(hard, idHard));
  assert(idA.device == idHard.device && idA.inode == idHard.inode);
  assert(idA.device != idB.device || idA.inode != idB.inode);
  assert(!std::remove(a.c_str()) && !readSimulatorFileIdentity(a, idA));
  assert(!std::remove(b.c_str()) && !std::remove(hard.c_str()) && !rmdir(dir));
  fatDir.entries.pop_back();
  names.clear();
  assert(!run(fatDir, 32, names));
  fatDir.readFails = true;
  names.clear();
  assert(!run(fatDir, 32, names));
  Block shortName = fat("CSSRUL~1CAC");
  Block longName(32);
  longName[0] = 0x41;
  longName[11] = 0x0f;
  longName[13] = checked_directory::fatChecksum(shortName.data());
  Dir lfn{{longName, shortName}, {{"css_rules.cache"}}};
  names.clear();
  assert(run(lfn, 32, names));
  lfn.blocks[0][13] ^= 1;
  names.clear();
  assert(!run(lfn, 32, names));
  lfn.blocks[0][13] ^= 1;
  lfn.entries[0].nameOk = false;
  names.clear();
  assert(!run(lfn, 32, names));
  Dir ex{exfat(), {{"book.bin"}}};
  names.clear();
  assert(run(ex, 64, names) && names.size() == 1);
  ex.blocks[2][2] = 1;
  names.clear();
  assert(!run(ex, 64, names));
  ex.blocks = exfat();
  ex.entries.clear();
  names.clear();
  assert(!run(ex, 64, names));
  ex.blocks.pop_back();
  names.clear();
  assert(!run(ex, 64, names));
  Dir malformed{{Block(32)}, {}};
  malformed.blocks[0][0] = 0x42;
  malformed.blocks[0][11] = 0x0f;
  names.clear();
  assert(!run(malformed, 32, names));
}
