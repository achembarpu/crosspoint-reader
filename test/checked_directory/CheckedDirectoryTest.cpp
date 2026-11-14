#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "BookCacheDerived.h"
#include "CheckedDirectory.h"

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
};
struct Dir {
  std::vector<Block> blocks;
  std::vector<Entry> entries;
  size_t position = 0, index = 0;
  unsigned seeks = 0;
  bool readFails = false, seekFails = false;
  bool seekSet(int n) {
    if (seekFails || n != 0) return false;
    ++seeks;
    position = index = 0;
    return true;
  }
  int read(void* out, size_t n) {
    if (readFails) return -1;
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
