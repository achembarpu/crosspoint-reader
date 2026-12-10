#include <HalStorage.h>
#include <Logging.h>
#include <esp_rom_crc.h>

#include <cassert>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>

#include "ProgressFile.h"

template <typename T, typename... Args>
auto makeUniqueNoThrow(Args&&... args) {
  return std::make_unique<T>(std::forward<Args>(args)...);
}

struct GfxRenderer {
  struct FrameBufferLoan {
    explicit FrameBufferLoan(GfxRenderer&) {}
  };
};

struct Epub {
  Epub(std::string path, const char*) : path(std::move(path)) {}
  bool load(bool, bool) { return path.ends_with(".epub") || path.ends_with(".txt"); }
  const std::string& getCachePath() const { return path; }
  void setupCacheDir() {}
  int getSpineIndexForTextReference() const { return 3; }
  const std::string& getPath() const { return path; }
  std::string getTitle() const { return {}; }
  std::string getAuthor() const { return {}; }
  std::string getProtectionError() const { return {}; }
  bool extractItemToFile(const char*, const char*) { return false; }

  std::string path;
};

struct Xtc {
  Xtc(std::string path, const char*) : path(std::move(path)) {}
  bool load() { return path.ends_with(".xtc"); }
  const std::string& getCachePath() const { return path; }
  void setupCacheDir() {}
  uint32_t getPageCount() const { return 90000; }

  std::string path;
};

struct ImageBlock {
  static void clearRenderFailures() {}
  static void setExtractor(Epub*, bool (*)(void*, const char*, const char*)) {}
};
struct {
  int embeddedStyle = 0;
} SETTINGS;
struct {
  void drawPopup(GfxRenderer&, int) {}
} GUI;
struct {
  bool loadForBook(const std::string&, const std::string&, const std::string&, const char*) { return true; }
} CLIPPINGS;
enum { STR_INDEXING, STR_SAVE_PROGRESS_FAILED };
int tr(int value) { return value; }

struct EpubReaderActivity {
  explicit EpubReaderActivity(std::string path) : bookPath(std::move(path)) {}
  std::string bookPath;
  GfxRenderer renderer;
  std::shared_ptr<Epub> epub;
  std::string loadProtectionError;
  std::optional<int> vocabularyMetadata;
  bool loadProgressUnavailable = false;
  int currentSpineIndex = 0, cachedSpineIndex = -1, nextPageNumber = 0, cachedChapterTotalPageCount = 0;
  std::optional<uint32_t> cachedVisibleTextOffset;

  bool loadBook();
  void disableFastInitialRefresh() {}
  void loadLinkStack() {}
  void loadCachedBookmarks() {}
};

struct XtcReaderActivity {
  explicit XtcReaderActivity(std::string path) : bookPath(std::move(path)) {}
  std::string bookPath;
  GfxRenderer renderer;
  std::shared_ptr<Xtc> xtc;
  bool loadProgressUnavailable = false;
  uint32_t currentPage = 0;
  std::optional<uint32_t> lastSavedPage;
  bool paintsPage = true;

  bool loadBook();
  void saveProgress();
  void renderBook();
  bool renderPage() { return paintsPage; }
};

// REFLOW_OPEN
namespace EpubReaderUtils {
// REFLOW_SAVE
}
// XTC_OPEN
// XTC_SAVE
// XTC_RENDER

struct SavedPosition {
  int spine;
  uint32_t page;
  int count;
  uint32_t offset;
};
constexpr SavedPosition first{0, 179, 702, 19753};
constexpr SavedPosition second{9, 299, 801, 134765};
constexpr SavedPosition third{10, 65538, 900, 1053976};
constexpr SavedPosition thirdReflow{10, 431, 900, 1053976};

bool saveAt(const std::string& path, const SavedPosition& target) {
  if (path.ends_with(".xtc")) {
    XtcReaderActivity reader(path);
    assert(reader.loadBook());
    reader.currentPage = target.page;
    reader.renderBook();
    return reader.lastSavedPage == reader.currentPage;
  }
  return EpubReaderUtils::saveProgress(Epub(path, ""), target.spine, target.page, target.count, target.offset);
}

void expectAt(const std::string& path, const SavedPosition& target) {
  if (path.ends_with(".xtc")) {
    XtcReaderActivity reader(path);
    assert(reader.loadBook() && reader.currentPage == target.page);
    return;
  }
  EpubReaderActivity reader(path);
  assert(reader.loadBook() && reader.epub);
  assert(reader.currentSpineIndex == target.spine && reader.cachedSpineIndex == target.spine);
  assert(reader.nextPageNumber == static_cast<int>(target.page) && reader.cachedChapterTotalPageCount == target.count);
  assert(reader.cachedVisibleTextOffset == target.offset);
}

void expectUnavailable(const std::string& path) {
  if (path.ends_with(".xtc")) {
    XtcReaderActivity reader(path);
    assert(!reader.loadBook() && reader.loadProgressUnavailable && !reader.xtc);
  } else {
    EpubReaderActivity reader(path);
    assert(!reader.loadBook() && reader.loadProgressUnavailable && !reader.epub);
  }
}

void replaceSequence(std::vector<uint8_t>& record, uint32_t sequence) {
  for (int i = 0; i < 4; ++i) record[4 + i] = static_cast<uint8_t>(sequence >> (8 * i));
  const uint32_t crc = esp_rom_crc32_le(0, record.data(), 20);
  for (int i = 0; i < 4; ++i) record[20 + i] = static_cast<uint8_t>(crc >> (8 * i));
}

int main() {
  for (const std::string path : {"/book/epub.fixture.epub", "/book/epub.fixture.txt", "/book/xtc.fixture.xtc"}) {
    const auto& next = path.ends_with(".xtc") ? third : thirdReflow;
    Storage = {};
    assert(saveAt(path, first));
    expectAt(path, first);
    assert(saveAt(path, second));
    expectAt(path, second);
    const auto initial = Storage.disk;

    // Power loss after every possible prefix of the replacement on an
    // already allocated slot. The independently stored previous record wins.
    for (int bytes = 0; bytes < 24; ++bytes) {
      Storage.disk = initial;
      Storage.interruptedWrite = bytes;
      bool cut = false;
      try {
        saveAt(path, next);
      } catch (const PowerCut&) {
        cut = true;
      }
      Storage.interruptedWrite = -1;
      assert(cut);
      expectAt(path, second);
      assert(saveAt(path, next));
      expectAt(path, next);
    }

    using CloseFault = ProgressStorage::CloseFault;
    for (auto fault : {CloseFault::BeforeCommit, CloseFault::AfterCommit}) {
      Storage.disk = initial;
      Storage.closeFault = fault;
      bool cut = false;
      try {
        saveAt(path, next);
      } catch (const PowerCut&) {
        cut = true;
      }
      Storage.closeFault = CloseFault::None;
      assert(cut);
      expectAt(path, fault == CloseFault::BeforeCommit ? second : next);
    }

    Storage.disk = initial;
    Storage.closeFault = CloseFault::ReportFailure;
    assert(!saveAt(path, next));
    Storage.closeFault = CloseFault::None;
    expectAt(path, second);

    Storage.disk = initial;
    Storage.shortWrite = 15;
    assert(!saveAt(path, next));
    Storage.shortWrite = -1;
    expectAt(path, second);

    Storage.disk = initial;
    Storage.failedRead = path + "/progress.1";
    expectUnavailable(path);
    assert(Storage.disk == initial);
    Storage.failedRead.clear();
    Storage.failedOpen = path + "/progress.1";
    expectUnavailable(path);
    const bool xtc = path.ends_with(".xtc");
    const auto format = xtc ? ProgressFile::Format::Xtc : ProgressFile::Format::Reflowable;
    const uint8_t attempted[4] = {4, 0, 2, 0};
    assert(!ProgressFile::save(path, format, attempted, sizeof(attempted)));
    assert(Storage.disk == initial);
    Storage.failedOpen.clear();

    Storage.scans = Storage.opens = Storage.writes = 0;
    assert(saveAt(path, next));
    expectAt(path, next);
    assert(Storage.scans == 0);
    const auto writes = Storage.writes;
    assert(saveAt(path, next));
    assert(Storage.writes == writes);

    Storage.disk = initial;
    replaceSequence(Storage.disk.at(path + "/progress.0"), UINT32_MAX - 1);
    replaceSequence(Storage.disk.at(path + "/progress.1"), UINT32_MAX);
    expectAt(path, second);
    assert(saveAt(path, next));
    expectAt(path, next);  // Sequence zero follows UINT32_MAX.
    replaceSequence(Storage.disk.at(path + "/progress.1"), 0);
    expectUnavailable(path);  // Two different records with the same sequence.

    Storage = {};
    if (path.ends_with(".xtc")) {
      Storage.disk[path + "/progress.bin"] = {2, 0, 1, 0};  // Page 65,538.
      expectAt(path, third);
      XtcReaderActivity reader(path);
      assert(reader.loadBook());
      reader.currentPage = second.page;
      reader.paintsPage = false;
      reader.renderBook();
      assert(!Storage.disk.contains(path + "/progress.0"));
      expectAt(path, third);
    } else {
      Storage.disk[path + "/progress.bin"] = {0, 0, 179, 0, 190, 2, 41, 77, 0, 0};
      // A valid spine-zero record must bypass the first-open text reference.
      expectAt(path, first);
    }

    const auto legacy = Storage.disk;
    Storage.interruptedWrite = 5;
    try {
      saveAt(path, second);
      assert(false);
    } catch (const PowerCut&) {
    }
    Storage.interruptedWrite = -1;
    expectAt(path, path.ends_with(".xtc") ? third : first);
    assert(saveAt(path, second));
    expectAt(path, second);
    assert(Storage.disk.at(path + "/progress.bin") == legacy.at(path + "/progress.bin"));

    Storage = {};
    Storage.disk[path + "/progress.bin.tmp"] = {9, 0, 3, 0};
    expectUnavailable(path);
    assert(Storage.disk.size() == 1);
    Storage = {};
    Storage.disk[path + "/progress.bin"] = std::vector<uint8_t>(27);
    expectUnavailable(path);
    assert(Storage.disk.size() == 1);
    Storage = {};
    Storage.failedScan = true;
    expectUnavailable(path);
    assert(Storage.disk.empty());

    Storage = {};
    Storage.interruptedWrite = 5;
    try {
      saveAt(path, second);
      assert(false);
    } catch (const PowerCut&) {
    }
    Storage.interruptedWrite = -1;
    assert(saveAt(path, second));
    expectAt(path, second);
    std::printf("%s: exact resume after interrupted save and retry\n", path.c_str());
  }
}
