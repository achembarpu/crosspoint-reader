"""Exercise the reader's status lookup across one page's render passes."""

import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "src/activities/reader/EpubReaderActivity.cpp").read_text()
signature = "void EpubReaderActivity::renderStatusBar("
method = (signature + source.split(signature, 1)[1].split(
    "\n\n// ---------------------------------------------------------------------------\n// Toolbar reader menu", 1
)[0]).replace("EpubReaderActivity::", "Reader::")

harness = r"""
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <optional>
#include <string>
#include <utility>

static bool counting = false;
static size_t allocations = 0;
void* operator new(size_t size) {
  if (counting) ++allocations;
  if (void* p = std::malloc(size)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

enum Message { STR_BT_CONNECTED_TO, STR_BT_LOW_MEMORY, STR_BT_CONNECTING, STR_BT_FAILED,
               STR_AUTO_TURN_ENABLED, STR_UNNAMED };
const char* tr(Message id) {
  switch (id) {
    case STR_BT_CONNECTED_TO: return "Connected to %s";
    case STR_BT_LOW_MEMORY: return "Low memory";
    case STR_BT_CONNECTING: return "Connecting";
    case STR_BT_FAILED: return "Failed";
    case STR_AUTO_TURN_ENABLED: return "Auto ";
    case STR_UNNAMED: return "Unnamed";
  }
  return "";
}
namespace bleturner {
enum class LinkNote { None, Connected, LowMemory, Connecting, Failed };
LinkNote current = LinkNote::None;
LinkNote linkNote() { return current; }
struct Peer { char name[16] = "Remote"; char addr[16] = "address"; };
Peer linked() { return {}; }
}
struct LinkNoteTitle {
  bleturner::LinkNote draw(bool, bleturner::LinkNote note) const { return note; }
};
struct CrossPointSettings {
  enum class STATUS_BAR_TITLE { CHAPTER_TITLE, BOOK_TITLE };
  struct Spec {
    STATUS_BAR_TITLE titleMode = STATUS_BAR_TITLE::CHAPTER_TITLE;
    bool showsTitle() const { return true; }
  } spec;
  Spec statusBarSpec() const { return spec; }
} settings;
#define SETTINGS settings
struct UITheme {
  struct Metrics { int statusBarVerticalMargin = 1; };
  static UITheme& getInstance() { static UITheme theme; return theme; }
  int getStatusBarHeight() const { return 16; }
  int getProgressBarHeight() const { return 2; }
  Metrics getMetrics() const { return {}; }
};
struct Renderer {} renderer;
struct GUIType {
  std::string displayed;
  void drawStatusBar(Renderer&, float, int, int, std::string title, int, int, bool, bool, bool) {
    displayed = title;
  }
} GUI;
struct Section {
  int currentPage = 2;
  int estimatedTotalPages() const { return 100; }
  bool isBuilding() const { return false; }
};
struct Epub {
  struct TocItem { std::string title, href, anchor; };
  std::string title = std::string(64, 'T');
  std::string href = std::string(160, 'H');
  std::string anchor = std::string(80, 'A');
  mutable int spineReads = 0;
  mutable int tocReads = 0;
  mutable size_t metadataBytes = 0;
  bool missingIndex = false;
  bool emptyTitle = false;
  float calculateProgress(int, float page) const { return page; }
  int getTocIndexForSpineIndex(int) const {
    ++spineReads;
    metadataBytes += href.size();
    std::string loadedHref = href;
    return missingIndex ? -1 : 0;
  }
  TocItem getTocItem(int) const {
    ++tocReads;
    metadataBytes += (emptyTitle ? 0 : title.size()) + href.size() + anchor.size();
    return {emptyTitle ? std::string{} : title, href, anchor};
  }
  std::string getTitle() const { return "Book title"; }
};
struct Reader {
  Section chapter;
  Section* section = &chapter;
  Epub book;
  Epub* epub = &book;
  Renderer& renderer = ::renderer;
  int currentSpineIndex = 0;
  bool automaticPageTurnActive = false;
  unsigned long pageTurnDuration = 1000;
  bool currentPageBookmarked = false;
  LinkNoteTitle linkNoteTitle;
  void renderStatusBar(std::optional<std::string>* chapterTitle = nullptr) const;
};
""" + method + r"""

int main() {
  Reader reader;
  GUI.displayed.reserve(1024);
  allocations = 0;
  counting = true;
  reader.renderStatusBar();
  reader.renderStatusBar();
  counting = false;
  const size_t oldAllocations = allocations;
  const size_t oldBytes = reader.book.metadataBytes;
  assert(reader.book.spineReads == 2 && reader.book.tocReads == 2 && GUI.displayed == reader.book.title);

  reader.book.spineReads = reader.book.tocReads = 0;
  reader.book.metadataBytes = 0;
  allocations = 0;
  std::optional<std::string> title;
  counting = true;
  reader.renderStatusBar(&title);
  reader.renderStatusBar(&title);
  counting = false;
  assert(reader.book.spineReads == 1 && reader.book.tocReads == 1 && GUI.displayed == reader.book.title);
  assert(reader.book.metadataBytes * 2 == oldBytes && allocations < oldAllocations);
  std::printf("two status draws: metadata bytes %zu -> %zu, allocations %zu -> %zu\n",
              oldBytes, reader.book.metadataBytes, oldAllocations, allocations);

  bleturner::current = bleturner::LinkNote::Connected;
  reader.renderStatusBar(&title);
  assert(GUI.displayed == "Connected to Remote");
  bleturner::current = bleturner::LinkNote::None;
  settings.spec.titleMode = CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE;
  reader.renderStatusBar(&title);
  assert(GUI.displayed == "Book title");
  settings.spec.titleMode = CrossPointSettings::STATUS_BAR_TITLE::CHAPTER_TITLE;
  reader.renderStatusBar(&title);
  assert(GUI.displayed == reader.book.title);

  std::optional<std::string> nextPage;
  reader.book.missingIndex = true;
  reader.renderStatusBar(&nextPage);
  assert(GUI.displayed == "Unnamed" && !nextPage);
  reader.book.missingIndex = false;
  reader.book.emptyTitle = true;
  reader.renderStatusBar(&nextPage);
  assert(GUI.displayed.empty() && !nextPage);
  reader.book.emptyTitle = false;
  reader.book.title = "New chapter";
  reader.renderStatusBar(&nextPage);
  assert(GUI.displayed == "New chapter" && nextPage);

  std::optional<std::string> longPage;
  reader.book.title = std::string(200, 'L');
  reader.renderStatusBar(&longPage);
  assert(GUI.displayed == reader.book.title && !longPage);
}
"""

with tempfile.TemporaryDirectory(prefix="epub-status-io-") as directory:
    test_source = Path(directory) / "status_io.cpp"
    executable = Path(directory) / "status_io"
    test_source.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(test_source), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
