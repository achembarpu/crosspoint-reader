#include <cassert>
#include <string>

#include "BookCacheUtils.h"
#include "HalStorage.h"

FakeStorage Storage;
int main() {
  const std::string root = "/.crosspoint/epub_123";
  Storage.entries[root] = true;
  for (const char* name : {"progress.bin",
                           "progress.bin.tmp",
                           "links.bin",
                           "unknown.user",
                           "book.bin",
                           "img_0_0.jpg",
                           "img_0_0.jpg.tmp",
                           "book.bin.tmp",
                           "img_0_0.pxc",
                           "img_0_x123_0.gif",
                           "img_0_x123_0.pxc",
                           "img_0_x123_notes.gif",
                           "img_0_x123_0_v2.pxc",
                           "img_0_x123_0_v2.pxc.tmp",
                           "thumb_120.bmp",
                           "thumb_120.bmp.unsupported",
                           "thumb_gray_120.bmp",
                           "thumb_gray_120.bmp.tmp",
                           ".gray-cover.jpg",
                           ".gray-cover.png",
                           ".dual-cover.jpg",
                           ".dual-cover.jpg.tmp",
                           ".cover.gif.tmp",
                           ".dual-cover.png",
                           "cover_original_v2.bmp",
                           "cover_original_v2.bmp.tmp",
                           "cover.bmp.tmp",
                           "cover_legacy_v3_crop.bmp",
                           "css_rules.cache", "css_rules.cache.tmp", "css_rules.cache.bak", ".tmp.css"})
    Storage.entries[root + "/" + name] = false;
  Storage.contents[root + "/progress.bin"] = "saved-progress";
  Storage.contents[root + "/progress.bin.tmp"] = "recoverable-progress";
  Storage.contents[root + "/links.bin"] = "saved-links";
  Storage.entries[root + "/sections"] = true;
  Storage.entries[root + "/sections/0.bin"] = false;
  Storage.entries[root + "/sections/0.alt.bin"] = false;
  Storage.entries[root + "/sections/notes.user"] = false;
  // An unowned legacy replacement or active CSS transaction must be left
  // intact before any other cache file is removed.
  assert(!clearBookDerivedCache(root));
  assert(Storage.entries.count(root + "/book.bin"));
  assert(Storage.entries.count(root + "/css_rules.cache"));
  assert(Storage.entries.count(root + "/css_rules.cache.tmp"));
  assert(Storage.entries.count(root + "/css_rules.cache.bak"));
  Storage.entries.erase(root + "/css_rules.cache.tmp");
  Storage.entries.erase(root + "/css_rules.cache.bak");
  assert(clearBookDerivedCache(root));
  assert(Storage.contents[root + "/progress.bin"] == "saved-progress");
  assert(Storage.contents[root + "/progress.bin.tmp"] == "recoverable-progress");
  assert(Storage.contents[root + "/links.bin"] == "saved-links");
  for (const char* name : {"progress.bin", "progress.bin.tmp", "links.bin", "unknown.user", "img_0_x123_notes.gif", ".tmp.css"})
    assert(Storage.entries.count(root + "/" + name));
  assert(Storage.entries.count(root + "/sections/notes.user"));
  assert(Storage.entries.count(root + "/sections/0.bin"));
  assert(Storage.entries.count(root + "/sections/0.alt.bin"));
  for (const char* name : {"book.bin",
                           "book.bin.tmp",
                           "img_0_0.jpg",
                           "img_0_0.jpg.tmp",
                           "img_0_0.pxc",
                           "img_0_x123_0.gif",
                           "img_0_x123_0.pxc",
                           "img_0_x123_0_v2.pxc",
                           "img_0_x123_0_v2.pxc.tmp",
                           "thumb_120.bmp",
                           "thumb_120.bmp.unsupported",
                           "thumb_gray_120.bmp",
                           "thumb_gray_120.bmp.tmp",
                           ".gray-cover.jpg",
                           ".gray-cover.png",
                           ".dual-cover.jpg",
                           ".dual-cover.jpg.tmp",
                           ".cover.gif.tmp",
                           ".dual-cover.png",
                           "cover_original_v2.bmp",
                           "cover_original_v2.bmp.tmp",
                           "cover.bmp.tmp",
                           "cover_legacy_v3_crop.bmp",
                           "css_rules.cache"})
    assert(!Storage.entries.count(root + "/" + name));
  assert(invalidateBookDerivedCache("/book.epub"));
  Storage.entries[root + "/book.bin"] = false;
  Storage.failRemove = root + "/book.bin";
  assert(!invalidateBookDerivedCache("/book.epub"));
  assert(Storage.entries.count(root + "/progress.bin"));
  assert(Storage.contents[root + "/progress.bin"] == "saved-progress");
  assert(Storage.contents[root + "/progress.bin.tmp"] == "recoverable-progress");
  assert(Storage.contents[root + "/links.bin"] == "saved-links");
  assert(!clearBookDerivedCache("/.crosspoint/epub_123/../../other"));
  Storage.failRemove.clear();
  Storage.failScan = Storage.scans + 2;
  assert(!invalidateBookDerivedCache("/book.epub"));
  assert(Storage.entries.count(root + "/progress.bin"));
  Storage.failScan = Storage.scans + 3;
  assert(!invalidateBookDerivedCache("/book.epub"));
  assert(Storage.entries.count(root + "/sections/notes.user"));
  assert(Storage.entries.count(root + "/sections/0.bin"));
  assert(Storage.entries.count(root + "/sections/0.alt.bin"));
  Storage.entries.clear();
  Storage.failScan = 0;
  assert(invalidateBookDerivedCache("/book.epub"));

  // An unreadable transaction cannot identify its book. All generated caches
  // are invalidated without deleting any saved state or unrelated directory.
  const std::string other = "/.crosspoint/XTC_456";
  Storage.entries[root] = true;
  Storage.entries[other] = true;
  for (const auto& cache : {root, other}) {
    Storage.entries[cache + "/book.bin"] = false;
    Storage.entries[cache + "/progress.bin"] = false;
    Storage.entries[cache + "/progress.bin.tmp"] = false;
    Storage.entries[cache + "/links.bin"] = false;
    Storage.entries[cache + "/unknown"] = false;
  }
  Storage.entries["/.crosspoint/epub_notes"] = true;
  Storage.entries["/.crosspoint/epub_notes/book.bin"] = false;
  Storage.entries["/.crosspoint/sleep_123.bmp"] = false;
  Storage.entries["/.crosspoint/sleep_123.bmp.tmp"] = false;
  Storage.entries["/.crosspoint/sleep_notes.bmp"] = false;
  assert(invalidateAllBookDerivedCaches());
  assert(!Storage.entries.count("/.crosspoint/sleep_123.bmp"));
  assert(!Storage.entries.count("/.crosspoint/sleep_123.bmp.tmp"));
  assert(Storage.entries.count("/.crosspoint/sleep_notes.bmp"));
  for (const auto& cache : {root, other}) {
    assert(!Storage.entries.count(cache + "/book.bin"));
    for (const char* name : {"progress.bin", "progress.bin.tmp", "links.bin", "unknown"})
      assert(Storage.entries.count(cache + "/" + name));
  }
  assert(Storage.entries.count("/.crosspoint/epub_notes/book.bin"));
  Storage.entries[root + "/book.bin"] = false;
  Storage.failRemove = root + "/book.bin";
  assert(!invalidateAllBookDerivedCaches());
  assert(Storage.entries.count(root + "/progress.bin"));
  // Image cache cleanup leaves metadata, section layouts and user data intact.
  Storage.entries.clear();
  Storage.failRemove.clear();
  Storage.failScan = 0;
  Storage.entries[root] = true;
  Storage.entries[other] = true;
  for (const auto& cache : {root, other}) {
    for (const char* name : {"cover.bmp", "cover_original_v2.bmp", "thumb_120.bmp", "img_0_0.pxc",
                             "img_0_x123_0_v2.pxc", "img_0_x123_0_v2.pxc.tmp", ".cover.jpg.tmp", "img_0_0.jpg",
                             "img_0_0.jpg.tmp", "book.bin", "progress.bin", "unknown.user"})
      Storage.entries[cache + "/" + name] = false;
    Storage.entries[cache + "/sections"] = true;
    Storage.entries[cache + "/sections/0.bin"] = false;
  }
  Storage.entries["/.crosspoint/sleep_123.bmp"] = false;
  Storage.entries["/.crosspoint/sleep_123.bmp.tmp"] = false;
  Storage.entries["/.crosspoint/sleep_notes.bmp"] = false;
  Storage.entries["/.crosspoint/sleep_image_123_0.pxc"] = false;
  Storage.entries["/.crosspoint/sleep_image_123_0.pxc.tmp"] = false;
  Storage.entries["/.crosspoint/sleep_image_notes.pxc"] = false;
  Storage.entries["/.crosspoint/epub_notes"] = true;
  Storage.entries["/.crosspoint/epub_notes/cover.bmp"] = false;
  Storage.failRemove = root + "/cover.bmp";
  assert(!clearAllImageCaches());
  assert(Storage.entries.count(root + "/progress.bin"));
  Storage.failRemove.clear();
  assert(clearAllImageCaches());
  for (const auto& cache : {root, other}) {
    for (const char* name :
         {"cover.bmp", "cover_original_v2.bmp", "thumb_120.bmp", "img_0_0.pxc", "img_0_x123_0_v2.pxc",
          "img_0_x123_0_v2.pxc.tmp", ".cover.jpg.tmp", "img_0_0.jpg", "img_0_0.jpg.tmp"})
      assert(!Storage.entries.count(cache + "/" + name));
    for (const char* name : {"book.bin", "progress.bin", "unknown.user", "sections/0.bin"})
      assert(Storage.entries.count(cache + "/" + name));
  }
  assert(!Storage.entries.count("/.crosspoint/sleep_123.bmp"));
  assert(!Storage.entries.count("/.crosspoint/sleep_123.bmp.tmp"));
  assert(Storage.entries.count("/.crosspoint/sleep_notes.bmp"));
  assert(!Storage.entries.count("/.crosspoint/sleep_image_123_0.pxc"));
  assert(!Storage.entries.count("/.crosspoint/sleep_image_123_0.pxc.tmp"));
  assert(Storage.entries.count("/.crosspoint/sleep_image_notes.pxc"));
  assert(Storage.entries.count("/.crosspoint/epub_notes/cover.bmp"));

  // Only converted sleep images are disposable when the source changes.
  Storage.entries.clear();
  Storage.entries["/.crosspoint/sleep_123.bmp"] = false;
  Storage.entries["/.crosspoint/sleep_456.bmp.tmp"] = false;
  Storage.entries["/.crosspoint/sleep_notes.bmp"] = false;
  Storage.entries["/.crosspoint/sleep_frame.bin"] = false;
  Storage.entries["/.crosspoint/sleep_789.bmp"] = true;
  assert(invalidateSleepImageCache("/elsewhere/sleep.bmp"));
  assert(Storage.entries.count("/.crosspoint/sleep_123.bmp"));
  Storage.failRemove = "/.crosspoint/sleep_123.bmp";
  assert(!invalidateSleepImageCache("//SLEEP.bmp"));
  assert(Storage.entries.count("/.crosspoint/sleep_123.bmp"));
  Storage.failRemove.clear();
  assert(invalidateBookDerivedCache("/.SLEEP/new.bmp"));
  assert(!Storage.entries.count("/.crosspoint/sleep_123.bmp"));
  assert(!Storage.entries.count("/.crosspoint/sleep_456.bmp.tmp"));
  assert(Storage.entries.count("/.crosspoint/sleep_notes.bmp"));
  assert(Storage.entries.count("/.crosspoint/sleep_frame.bin"));
  assert(Storage.entries.count("/.crosspoint/sleep_789.bmp"));
  Storage.failScan = Storage.scans + 1;
  assert(!invalidateSleepImageCache("/sleep/new.bmp"));
}
