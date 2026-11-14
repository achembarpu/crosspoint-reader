#include <fcntl.h>
#include <unistd.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

constexpr int hostOpenFlags = O_CREAT | O_TRUNC | O_RDWR;
#include "CheckedDestination.h"
#include "CheckedDirectory.h"
#include "FsLib/FsLib.h"

class Device : public FsBlockDeviceInterface {
 public:
  bool failReads = false;
  Device(const char* path, uint32_t sectors) : sectors_(sectors) {
    fd_ = open(path, hostOpenFlags, 0600);
    assert(fd_ >= 0 && !ftruncate(fd_, static_cast<off_t>(sectors) * 512));
  }
  ~Device() override { close(fd_); }
  bool isBusy() override { return false; }
  Sector_t sectorCount() override { return sectors_; }
  bool syncDevice() override { return fsync(fd_) == 0; }
  bool readSector(Sector_t sector, uint8_t* dst) override { return readSectors(sector, dst, 1); }
  bool readSectors(Sector_t sector, uint8_t* dst, size_t n) override {
    if (failReads) return false;
    return pread(fd_, dst, n * 512, static_cast<off_t>(sector) * 512) == static_cast<ssize_t>(n * 512);
  }
  bool writeSector(Sector_t sector, const uint8_t* src) override { return writeSectors(sector, src, 1); }
  bool writeSectors(Sector_t sector, const uint8_t* src, size_t n) override {
    return pwrite(fd_, src, n * 512, static_cast<off_t>(sector) * 512) == static_cast<ssize_t>(n * 512);
  }

 private:
  int fd_;
  uint32_t sectors_;
};

void check(const char* path, bool exfat) {
  bool valid = true;
  assert(checked_destination::equivalent("/books/\xc3\xa4rger.epub", "/BOOKS/\xc3\x84RGER.EPUB", valid) && valid);
  assert(!checked_destination::equivalent("/books/\xc3\xa4rger.epub", "/books/other.epub", valid) && valid);
  valid = true;
  assert(!checked_destination::equivalent("/books/\xff.epub", "/books/a.epub", valid) && !valid);
  Device dev(path, exfat ? 0x100000 : 0x10000);
  uint8_t buffer[512];
  if (exfat) {
    ExFatFormatter format;
    assert(format.format(&dev, buffer));
  } else {
    FatFormatter format;
    assert(format.format(&dev, buffer));
  }
  FsVolume volume;
  assert(volume.begin(&dev));
  auto source = volume.open("/source.bin", O_CREAT | O_RDWR);
  auto destination = volume.open("/destination.bin", O_CREAT | O_RDWR);
  assert(source && destination && source.write("old", 3) == 3 && destination.write("new", 3) == 3);
  assert(source.close() && destination.close());
  assert(!volume.rename("/source.bin", "/destination.bin"));
  source = volume.open("/source.bin");
  destination = volume.open("/destination.bin");
  char oldBytes[3], newBytes[3];
  assert(source.read(oldBytes, sizeof(oldBytes)) == 3 && destination.read(newBytes, sizeof(newBytes)) == 3);
  assert(memcmp(oldBytes, "old", 3) == 0 && memcmp(newBytes, "new", 3) == 0);
  assert(source.close() && destination.close());
  assert(volume.rename("/source.bin", "/moved.bin"));
  assert(volume.remove("/moved.bin") && volume.remove("/destination.bin"));
  assert(volume.mkdir("/My Books"));
  auto book = volume.open("/My Books/Book.epub", O_CREAT | O_RDWR);
  assert(book && book.close());
  auto exact = [&](const std::string& name, bool mayBeMissing) {
    return checked_destination::exactPath(name, volume.fatType(), mayBeMissing,
                                          [&](const char* parent) { return volume.open(parent); });
  };
  assert(exact("/My Books/Book.epub", false));
  assert(!exact("/my books/Book.epub", false));
  assert(!exact("/My Books/book.epub", false));
  assert(!exact("/My Books/book.epub", true));
  assert(exact("/My Books/New.epub", true));
  assert(!exact("/my books/New.epub", true));
  assert(!exact("/My Books/New.epub", false));
  assert(volume.mkdir("/.crosspoint/epub_123"));
  for (int i = 0; i < 120; ++i) {
    const auto name = "/.crosspoint/epub_123/long_filename_" + std::to_string(i) + ".cache";
    auto file = volume.open(name.c_str(), O_CREAT | O_RDWR);
    if (!file) std::fprintf(stderr, "open failed at %d on %s (%u)\n", i, name.c_str(), volume.fatType());
    assert(file && file.close());
  }
  auto cache = volume.open("/.crosspoint/epub_123");
  assert(cache && cache.isDirectory());
  char name[768];
  size_t count = 0;
  assert(checked_directory::visit(cache, volume.fatType(), name, sizeof(name), [&](const char*, bool) {
    ++count;
    return true;
  }));
  assert(count == 120);
  count = 0;
  assert(checked_directory::visit(cache, volume.fatType(), name, sizeof(name), [&](const char* entry, bool) {
    ++count;
    const std::string full = std::string("/.crosspoint/epub_123/") + entry;
    return count % 2 || volume.remove(full.c_str());
  }));
  assert(count == 120);
  count = 0;
  assert(checked_directory::visit(cache, volume.fatType(), name, sizeof(name), [&](const char*, bool) {
    ++count;
    return true;
  }));
  assert(count == 60);
  assert(checked_destination::definitelyAbsent(cache, volume.fatType(), "a-new-book.epub", false));
  assert(checked_destination::definitelyAbsentPair(cache, volume.fatType(), "0.bin", "0.bin.bak", name, sizeof(name),
                                                   false));
  assert(!checked_destination::definitelyAbsentPair(cache, volume.fatType(), "0.bin", "backup.bin", name, sizeof(name),
                                                    false));
  auto section = volume.open("/.crosspoint/epub_123/0.bin", O_CREAT | O_RDWR);
  assert(section && section.close());
  assert(!checked_destination::definitelyAbsentPair(cache, volume.fatType(), "0.bin", "0.bin.bak", name, sizeof(name),
                                                    false));
  assert(volume.remove("/.crosspoint/epub_123/0.bin"));
  auto backup = volume.open("/.crosspoint/epub_123/0.bin.bak", O_CREAT | O_RDWR);
  assert(backup && backup.close());
  assert(!checked_destination::definitelyAbsentPair(cache, volume.fatType(), "0.bin", "0.bin.bak", name, sizeof(name),
                                                    false));
  assert(volume.remove("/.crosspoint/epub_123/0.bin.bak"));
  assert(!checked_destination::definitelyAbsent(cache, volume.fatType(), "LONG_FILENAME_0.CACHE", false));
  const char* unicodePath = "/.crosspoint/epub_123/\xc3\xa4rger.epub";
  auto unicode = volume.open(unicodePath, O_CREAT | O_RDWR);
  assert(unicode && unicode.close());
  assert(!checked_destination::definitelyAbsent(cache, volume.fatType(), "\xc3\x84RGER.EPUB", false));
  if (!exfat) {
    assert(cache.seekSet(0));
    uint8_t raw[32];
    std::string alias;
    while (cache.read(raw, sizeof(raw)) == 32) {
      if (!raw[0]) break;
      if (raw[0] == '.' || raw[0] == 0xe5 || (raw[11] & 0x08)) continue;
      for (unsigned i = 0; i < 8 && raw[i] != ' '; ++i) alias += static_cast<char>(raw[i]);
      if (raw[8] != ' ') {
        alias += '.';
        for (unsigned i = 8; i < 11 && raw[i] != ' '; ++i) alias += static_cast<char>(raw[i]);
      }
      break;
    }
    assert(!alias.empty());
    const std::string path = std::string("/.crosspoint/epub_123/") + alias;
    auto byAlias = volume.open(path.c_str());
    assert(byAlias && byAlias.close());
    assert(!checked_destination::definitelyAbsent(cache, volume.fatType(), alias.c_str(), false));
    assert(!checked_destination::definitelyAbsentPair(cache, volume.fatType(), alias.c_str(), "0.bin.bak", name,
                                                      sizeof(name), false));
  }
  assert(cache.close());
  auto root = volume.open("/");
  assert(root && checked_destination::definitelyAbsent(root, volume.fatType(), "new-root-book.epub", true));
  if (!exfat) {
    assert(root.seekSet(0));
    uint8_t raw[32];
    std::string alias;
    while (root.read(raw, sizeof(raw)) == 32) {
      if (!raw[0]) break;
      if (raw[11] != 0x10 || raw[0] == '.') continue;
      for (unsigned i = 0; i < 8 && raw[i] != ' '; ++i) alias += static_cast<char>(raw[i]);
      break;
    }
    assert(!alias.empty());
    const std::string aliasedParent = "/" + alias + "/New.epub";
    assert(!exact(aliasedParent, true));
  }
  assert(root.close());
  // Reopen on a fresh volume to prevent cache hits from hiding failed reads.
  FsVolume faultVolume;
  assert(faultVolume.begin(&dev));
  auto faultDir = faultVolume.open("/.crosspoint/epub_123");
  assert(faultDir && faultDir.isDirectory());
  dev.failReads = true;
  assert(!checked_destination::definitelyAbsent(faultDir, faultVolume.fatType(), "new-book.epub", false));
  assert(!checked_destination::definitelyAbsentPair(faultDir, faultVolume.fatType(), "0.bin", "0.bin.bak", name,
                                                    sizeof(name), false));
  dev.failReads = false;
  faultDir.close();
}
int main(int argc, char** argv) {
  assert(checked_destination::validAbsolutePath("/dir/book.epub"));
  assert(checked_destination::validAbsolutePath("/book.epub"));
  for (const auto path : {"", "/", "relative", "/dir/", "/dir//book", "/ dir/book", "/dir./book", "/dir/a?b"})
    assert(!checked_destination::validAbsolutePath(path));
  const std::string embeddedNull("/dir/a\0b", 8);
  assert(!checked_destination::validAbsolutePath(embeddedNull));
  assert(argc == 3);
  check(argv[1], false);
  check(argv[2], true);
}
