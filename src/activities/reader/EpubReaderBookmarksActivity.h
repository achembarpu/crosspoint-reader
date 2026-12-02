#pragma once
#include <Epub.h>

#include <memory>
#include <string>
#include <vector>

#include "../../BookmarkEntry.h"
#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

class EpubReaderBookmarksActivity final : public UiListActivity {
  enum ControlRow { FIND, ORDER, FIRST_BOOKMARK };
  struct BookmarkRow {
    size_t index;
    std::string subtitle;
  };

  std::shared_ptr<Epub> epub;
  std::string epubPath;
  std::vector<BookmarkEntry> bookmarks;
  // Keep the storage order for subsequent saves and cache subtitles for the visible set.
  std::vector<BookmarkRow> bookmarkRows;
  std::string query;
  bool bookOrder = false;
  bool confirmingDelete = false;
  OptionPopup confirmPopup;

 public:
  explicit EpubReaderBookmarksActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                       const std::shared_ptr<Epub>& epub, const std::string& epubPath);
  void onEnter() override;
  void render(RenderLock&&) override;

 private:
  int listCount() const override { return bookmarks.empty() ? 0 : FIRST_BOOKMARK + bookmarkRows.size(); }
  const BookmarkRow* bookmarkRow(int row) const;
  void rebuildBookmarkRows();
  void sortBookmarkRows();
  void populateRow(int row, freeink::ui::ListItem& item) const;
  void startFind();
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override;
#if FREEINK_CAP_TOUCH
  bool canSwipeDelete(int index) const override {
    const auto* row = bookmarkRow(index);
    return row && !bookmarks[row->index].unverifiedOwnership;
  }
  void swipeDelete(int index) override;
#endif
  // Popup handling runs before everything else each pass.
  bool handleCustomInput() override;
  // Back cancels with a result; Confirm opens on release and a hold shows actions.
  bool handleButtons() override;

  // Open the selected bookmark: finishes with a ProgressChangeResult for the reader.
  void openSelectedBookmark();

  void showStorageUnavailable();
  void startRename();
  void showBookmarkActions();

  // Opens the Cancel/Delete confirmation for the selected bookmark.
  void showDeleteConfirmation();

  // Delete the currently selected bookmark and persist the list
  void deleteSelectedBookmark();
};
