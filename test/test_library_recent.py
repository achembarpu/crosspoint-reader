"""Exercise the Library activity's opened-only rows and index-failure behavior."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'src/activities/library/LibraryListActivity.cpp').read_text()


def method(signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        if source[end] == '{':
            depth += 1
        elif source[end] == '}':
            depth -= 1
        end += 1
    return source[start:end].replace('LibraryListActivity::', 'Library::')


methods = '\n\n'.join(method(signature) for signature in (
    'int LibraryListActivity::pinnedCount()',
    'bool LibraryListActivity::openedOnly()',
    'const RecentBook* LibraryListActivity::storeBook(',
    'void LibraryListActivity::resolvePinned()',
    'void LibraryListActivity::refreshOverlap()',
    'bool LibraryListActivity::bookPathFor(',
    'void LibraryListActivity::openSelectedBook()',
    'void LibraryListActivity::showBookOptions(',
    'void LibraryListActivity::swipeDelete(',
    'void LibraryListActivity::promptDeleteBook(',
    'bool LibraryListActivity::pinnedOnly()',
    'int LibraryListActivity::bookRowCount()',
    'int LibraryListActivity::rowFor(',
    'bool LibraryListActivity::rowTextFor(',
))

harness = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace library {
enum class SortOrder { RecentAsc, RecentDesc, TitleAsc };
struct BookIdentity { uint64_t pathHash; uint32_t fileSize; };
struct ClixRecord { int row = -1; };
uint64_t clixPathHash(const char*, size_t) { return 1; }
}
using library::SortOrder;
bool isDescending(SortOrder order) { return order == SortOrder::RecentDesc; }
bool isRecentSort(SortOrder order) { return order != SortOrder::TitleAsc; }
constexpr int RECENT_TAB = 0;
constexpr int PINNED_TAB = 3;
enum { STR_LIBRARY_UNKNOWN_TITLE, STR_OPEN, STR_REMOVE_FROM_RECENTS, STR_DELETE,
       STR_LIBRARY_REBUILD, STR_LIBRARY, STR_BOOK_PIN, STR_BOOK_UNPIN, STR_BOOK_PIN_FAILED };
const char* tr(int) { return "Unknown"; }
#define LOG_ERR(...) ((void)0)
bool isBookPinned(const std::string&) { return false; }
bool setBookPinned(const std::string&, bool) { return true; }
struct Library;
struct RenderLock { explicit RenderLock(Library&) {} };
struct { void goToFullScreenMessage(const char*) {} } activityManager;

struct RecentBook { std::string path, title, author; };
struct RecentBooksStore {
  static constexpr int MAX_RECENT_BOOKS = 10;
  std::vector<RecentBook> books;
  const std::vector<RecentBook>& getBooks() const { return books; }
} RECENT_BOOKS;
struct { bool libraryRecentOpenedOnly = false; } SETTINGS;
struct HalFile { size_t fileSize() const { return 1; } };
struct { bool openFileForRead(const char*, const char*, HalFile&) { return true; } } Storage;
struct Index {
  bool opened = true;
  bool failOverlap = false;
  int overlapReads = 0;
  std::vector<int> overlaps;
  std::vector<RecentBook> books;
  bool isOpen() const { return opened; }
  size_t bookCount() const { return opened ? books.size() : 0; }
  bool recentRowsFor(const library::BookIdentity*, size_t count, uint16_t* out) {
    ++overlapReads;
    if (failOverlap) return false;
    for (size_t i = 0; i < count; ++i) out[i] = i < overlaps.size() ? overlaps[i] : 0xffff;
    return true;
  }
  uint16_t ordinalForRow(SortOrder, uint16_t row) const {
    return opened && row < books.size() ? row : 0xffff;
  }
  bool readRecord(uint16_t row, library::ClixRecord& out) const {
    if (row >= books.size()) return false;
    out.row = row;
    return true;
  }
  bool readPath(const library::ClixRecord& rec, std::string& path) const { path = books[rec.row].path; return true; }
  bool readAuthor(const library::ClixRecord& rec, std::string& author) const { author = books[rec.row].author; return true; }
  bool readTitle(const library::ClixRecord& rec, std::string& title) const { title = books[rec.row].title; return true; }
  bool readName(const library::ClixRecord& rec, std::string& name) const { name = books[rec.row].path; return true; }
};
struct App { void clearTapFlash() {} } app;
struct Popup {
  std::string title;
  int count = 0;
  std::function<void(int)> action;
  void show(const char*, const char* itemTitle, const char* const*, int n, int, std::function<void(int)> callback) {
    title = itemTitle; count = n; action = std::move(callback);
  }
};
struct Library {
  int activeTabIndex = 0;
  SortOrder sortOrder = SortOrder::RecentDesc;
  std::string query;
  int pinnedTotal = 0;
  bool pinnedOverlapAvailable = true;
  uint16_t pinnedAscRows[10] = {}, overlapRows[10] = {};
  std::unique_ptr<uint16_t[]> filtered = std::make_unique<uint16_t[]>(10);
  int overlapCount = 0, filteredCount = 0, selected = 0;
  Index index;
  struct Nav {
    std::atomic<int> selected{0};
    void requestSelection(int index) { selected = index; }
  } nav;
  std::string openedPath, deletedPath, deletedTitle, removedPath, removedTitle;
  Popup optionPopup;
  int listCount() const { return bookRowCount(); }
  void requestUpdate() {}
  void swallowHeldReleases() {}
  void promptRemoveRecentBook(const std::string& path, const std::string& title) { removedPath = path; removedTitle = title; }
  void promptRebuildIndex() {}
  Nav& activeNav() { return nav; }
  int selectedEntry() const { return selected; }
  void openBookByPath(const std::string& path) { openedPath = path; }
  void promptDeleteBookByPath(const std::string& path, const std::string& title) { deletedPath = path; deletedTitle = title; }
  void promptDeleteBook(int);
  int pinnedCount() const;
  bool openedOnly() const;
  const RecentBook* storeBook(int entry) const;
  void resolvePinned();
  void refreshOverlap();
  bool bookPathFor(int entry, std::string& path);
  void openSelectedBook();
  void showBookOptions(int entry);
  void swipeDelete(int entry);
  bool pinnedOnly() const;
  int bookRowCount() const;
  int rowFor(int entry) const;
  bool rowTextFor(int entry, std::string& title, std::string& author, std::string* fileName = nullptr);
};
'''

checks = r'''
int main() {
  RECENT_BOOKS.books = {{"/a.epub", "Alpha", "A"}, {"/b.txt", "Beta", "B"}, {"/c.epub", "Gamma", "C"}};
  Library view;
  view.index.books = {{"/a.epub", "Alpha", "A"}, {"/new.epub", "New", "N"},
                      {"/b.txt", "Beta", "B"}, {"/c.epub", "Gamma", "C"}};
  view.index.overlaps = {0, 2, 3};
  view.resolvePinned();
  assert(view.pinnedCount() == 3 && view.bookRowCount() == 4);
  assert(view.rowFor(3) == 2);  // Existing default overlay skips duplicates.
  view.selected = 0; view.openSelectedBook(); assert(view.openedPath == "/a.epub");
  view.sortOrder = SortOrder::RecentAsc;
  assert(view.pinnedCount() == 0 && view.bookRowCount() == 4);

  SETTINGS.libraryRecentOpenedOnly = true;
  view.index.failOverlap = true;
  const int reads = view.index.overlapReads;
  view.resolvePinned();
  assert(view.index.overlapReads == reads);  // No index reads needed for opened-only rows.
  assert(view.bookRowCount() == 3 && view.pinnedCount() == 3);
  std::string title, author, path;
  assert(view.rowTextFor(0, title, author, &path));
  assert(title == "Gamma" && author == "C" && path == "/c.epub");
  view.selected = 0; view.openSelectedBook(); assert(view.openedPath == "/c.epub");
  view.swipeDelete(0); assert(view.deletedPath == "/c.epub" && view.deletedTitle == "Gamma");
  view.showBookOptions(0);
  assert(view.optionPopup.title == "Gamma" && view.optionPopup.count == 5);
  view.optionPopup.action(1); assert(view.removedPath == "/c.epub" && view.removedTitle == "Gamma");
  view.optionPopup.action(2); assert(view.deletedPath == "/c.epub");
  view.sortOrder = SortOrder::RecentDesc;
  assert(view.rowTextFor(0, title, author, &path) && path == "/a.epub");
  view.swipeDelete(0); assert(view.deletedPath == "/a.epub");
  assert(!view.rowTextFor(-1, title, author, &path));
  assert(view.storeBook(3) == nullptr);

  view.index.opened = false; view.resolvePinned();
  assert(view.bookRowCount() == 3);
  view.selected = 1; view.openSelectedBook(); assert(view.openedPath == "/b.txt");
  RECENT_BOOKS.books.clear(); view.resolvePinned(); assert(view.bookRowCount() == 0);
  for (int i = 0; i < 12; ++i) RECENT_BOOKS.books.push_back({"/book" + std::to_string(i), "Title", "Author"});
  view.sortOrder = SortOrder::RecentAsc; view.resolvePinned();
  assert(view.bookRowCount() == 10 && view.storeBook(0)->path == "/book9");
  assert(view.storeBook(9)->path == "/book0" && view.storeBook(10) == nullptr);

  RECENT_BOOKS.books = {{"/a.epub", "Alpha", "A"}, {"/b.txt", "Beta", "B"}};
  view.index.opened = true; view.index.failOverlap = true;
  SETTINGS.libraryRecentOpenedOnly = false;
  view.resolvePinned();
  assert(view.pinnedCount() == 0 && view.bookRowCount() == 4);  // Existing failure fallback.
  SETTINGS.libraryRecentOpenedOnly = true;
  assert(view.pinnedCount() == 2 && view.bookRowCount() == 2);  // Store was not discarded.
  view.query = "new"; view.filteredCount = 1; view.filtered[0] = 1;
  assert(view.pinnedCount() == 0 && view.bookRowCount() == 1 && view.rowFor(0) == 1);
  assert(view.rowTextFor(0, title, author, &path) && path == "/new.epub");
  view.query.clear(); view.activeTabIndex = 1; view.sortOrder = SortOrder::TitleAsc;
  assert(view.pinnedCount() == 0 && view.bookRowCount() == 4);
}
'''

with tempfile.TemporaryDirectory(prefix='library-recent-') as directory:
    cpp = Path(directory) / 'test.cpp'
    executable = Path(directory) / 'test'
    cpp.write_text(harness + '\n' + methods + '\n' + checks)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-UNDEBUG', str(cpp), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print('Library Recent regression checks passed')
