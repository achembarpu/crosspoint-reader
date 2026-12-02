#include "EpubReaderBookmarksActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <LibraryText.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>

#include "../../util/BookmarkFile.h"
#include "BookmarkDestination.h"
#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"

namespace fui = freeink::ui;

namespace {
constexpr int ENTER_ACTIONS_MODE_MS = 700;
}  // namespace

EpubReaderBookmarksActivity::EpubReaderBookmarksActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                         const std::shared_ptr<Epub>& epub, const std::string& epubPath)
    : UiListActivity("EpubReaderBookmarks", renderer, mappedInput, /*wantsTouchLongPress=*/true),
      epub(epub),
      epubPath(epubPath) {}

void EpubReaderBookmarksActivity::onEnter() {
  UiListActivity::onEnter();

  if (!epub) {
    return;
  }

  const auto status = BookmarkFile::load(epubPath, bookmarks);
  LOG_DBG("EPB", "Loaded %d bookmarks for book: %s", static_cast<int>(bookmarks.size()), epubPath.c_str());
  rebuildBookmarkRows();
  if (!bookmarkRows.empty()) nav.requestSelection(FIRST_BOOKMARK);
  if (status == BookmarkFile::LoadResult::Unavailable) showStorageUnavailable();
  if (status == BookmarkFile::LoadResult::LoadedWithWarning || status == BookmarkFile::LoadResult::Recovered) {
    const char* options[] = {tr(STR_OK_BUTTON)};
    confirmPopup.showMessage(tr(STR_BOOKMARKS),
                             status == BookmarkFile::LoadResult::Recovered ? tr(STR_BOOKMARK_RECOVERED)
                                                                           : tr(STR_BOOKMARK_RECOVERED_READONLY),
                             options, 1, 0, [](int) {});
    requestUpdate();
  }
}

const EpubReaderBookmarksActivity::BookmarkRow* EpubReaderBookmarksActivity::bookmarkRow(const int row) const {
  return row >= FIRST_BOOKMARK && row < listCount() ? &bookmarkRows[row - FIRST_BOOKMARK] : nullptr;
}

void EpubReaderBookmarksActivity::rebuildBookmarkRows() {
  bookmarkRows.clear();
  const auto needle = library::fold(query);
  bookmarkRows.reserve(bookmarks.size());
  for (size_t index = 0; index < bookmarks.size(); ++index) {
    const auto& bookmark = bookmarks[index];
    if (!needle.empty() && library::fold(bookmark.name).find(needle) == std::string::npos &&
        library::fold(bookmark.summary).find(needle) == std::string::npos) {
      continue;
    }

    const auto tocIndex = epub->getTocIndexForSpineIndex(bookmark.computedSpineIndex);
    const auto tocTitle = (tocIndex >= 0) ? epub->getTocTitle(tocIndex) : tr(STR_UNNAMED);
    std::string subtitle = bookmark.unverifiedOwnership ? std::string(tr(STR_BOOKMARK_LEGACY_UNVERIFIED)) + " - " : "";
    subtitle += std::to_string((int)(std::clamp(bookmark.percentage, 0.0f, 1.0f) * 100.0f + 0.5f)) + "% - ";
    if (bookmark.computedChapterPageCount > 0) {
      subtitle += std::to_string(bookmark.computedChapterProgress + 1) + "/" +
                  std::to_string(bookmark.computedChapterPageCount) + " - ";
    }
    subtitle += tocTitle;
    bookmarkRows.push_back({index, std::move(subtitle)});
  }
  if (bookOrder) sortBookmarkRows();
}

void EpubReaderBookmarksActivity::sortBookmarkRows() {
  const auto spineCount = epub->getSpineItemsCount();
  std::sort(bookmarkRows.begin(), bookmarkRows.end(), [&](const BookmarkRow& a, const BookmarkRow& b) {
    if (bookOrder) {
      const auto& left = bookmarks[a.index];
      const auto& right = bookmarks[b.index];
      const bool leftAnchored = left.hasVisibleTextOffset && canOpenBookmark(left, spineCount);
      const bool rightAnchored = right.hasVisibleTextOffset && canOpenBookmark(right, spineCount);
      if (leftAnchored != rightAnchored) return leftAnchored;
      if (leftAnchored && bookmarkOrderKey(left) != bookmarkOrderKey(right)) {
        return bookmarkOrderKey(left) < bookmarkOrderKey(right);
      }
    }
    return a.index < b.index;
  });
}

void EpubReaderBookmarksActivity::populateRow(const int row, fui::ListItem& item) const {
  item.actionValue = static_cast<int16_t>(row);
  if (row == FIND) {
    item.label = tr(STR_FIND_BOOKMARKS);
    if (!query.empty()) item.subtitle = query.c_str();
  } else if (row == ORDER) {
    item.label = tr(STR_BOOKMARK_SORT);
    item.value = bookOrder ? tr(STR_BOOKMARK_BOOK_ORDER) : tr(STR_BOOKMARK_NEWEST_FIRST);
  } else if (const auto* entry = bookmarkRow(row)) {
    const auto& bookmark = bookmarks[entry->index];
    item.label = bookmark.name.empty() ? bookmark.summary.c_str() : bookmark.name.c_str();
    item.subtitle = entry->subtitle.c_str();
    item.icon = listIconFor(UIIcon::Bookmark, 32);
  }
}

void EpubReaderBookmarksActivity::startFind() {
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_FIND_BOOKMARKS), query,
                                                           BookmarkEntry::MAX_NAME_LENGTH, InputType::Text);
  if (!keyboard) {
    LOG_ERR("EPB", "OOM: bookmark search keyboard");
    return;
  }
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    if (result.isCancelled) return;
    RenderLock lock;
    closeRouting();
    query = std::get<KeyboardResult>(result.data).text;
    rebuildBookmarkRows();
    nav.reset();
    nav.requestSelection(bookmarkRows.empty() ? FIND : FIRST_BOOKMARK);
    requestUpdate();
  });
}

void EpubReaderBookmarksActivity::openSelectedBookmark() {
  const auto* row = bookmarkRow(nav.selected);
  if (!epub || !row) return;
  const auto& bookmark = bookmarks[row->index];
  if (!canOpenBookmark(bookmark, epub->getSpineItemsCount())) {
    // Older offsets can refer to an image-only page, so even an offset and
    // matching page count cannot prove its image occurrence after reflow.
    const char* options[] = {tr(STR_OK_BUTTON)};
    confirmPopup.showMessage(tr(STR_BOOKMARKS), tr(STR_BOOKMARK_LOCATION_UNAVAILABLE), options, 1, 0, [](int) {});
    requestUpdate();
    return;
  }
  setResult(bookmarkDestination(bookmark));
  finish();
}

void EpubReaderBookmarksActivity::activateIndex(const int index) {
  if (confirmPopup.isActive()) return;
  // The interaction table can deliver a row index captured before a delete
  // shrank the list; the next render re-registers the rows.
  if (index < 0 || index >= listCount()) return;
  // The tapped row leaves this screen; a lingering flash would gray an
  // unrelated row on the next render.
  app.clearTapFlash();
  nav.selected = index;
  if (index == FIND) {
    startFind();
  } else if (index == ORDER) {
    RenderLock lock;
    closeRouting();
    bookOrder = !bookOrder;
    sortBookmarkRows();
    requestUpdate();
  } else {
    openSelectedBookmark();
  }
}

void EpubReaderBookmarksActivity::onRowLongPress(const int index) {
  if (confirmPopup.isActive()) return;
  if (!bookmarkRow(index)) return;
  app.clearTapFlash();
  nav.selected = index;
  showBookmarkActions();
}

bool EpubReaderBookmarksActivity::handleCustomInput() {
  // Bookmark action or delete confirmation popup.
  if (confirmPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;
  if (confirmingDelete) {
    // Popup dismissed without a selection (Back button or tap outside): cancel delete
    confirmingDelete = false;
    requestUpdate();
    return true;
  }
  return false;
}

bool EpubReaderBookmarksActivity::handleButtons() {
  if (bookmarkRow(nav.selected) &&
      mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, ENTER_ACTIONS_MODE_MS)) {
    showBookmarkActions();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    ActivityResult result;
    result.isCancelled = true;
    setResult(std::move(result));
    finish();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateIndex(nav.selected);
    return true;
  }

  return false;
}

void EpubReaderBookmarksActivity::showStorageUnavailable() {
  const char* options[] = {tr(STR_OK_BUTTON)};
  confirmPopup.showMessage(tr(STR_BOOKMARKS), tr(STR_BOOKMARK_STORAGE_UNAVAILABLE), options, 1, 0, [](int) {});
  requestUpdate();
}

void EpubReaderBookmarksActivity::startRename() {
  const auto* row = bookmarkRow(nav.selected);
  if (!row) return;

  app.clearTapFlash();
  const size_t renameIndex = row->index;
  auto keyboard =
      makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_RENAME), bookmarks[renameIndex].name,
                                               BookmarkEntry::MAX_NAME_LENGTH, InputType::Text);
  if (!keyboard) {
    LOG_ERR("EPB", "OOM: bookmark rename keyboard");
    return;
  }
  startActivityForResult(std::move(keyboard), [this, renameIndex](const ActivityResult& result) {
    if (result.isCancelled) return;
    RenderLock lock;
    closeRouting();
    std::string previousName = std::move(bookmarks[renameIndex].name);
    bookmarks[renameIndex].name = std::get<KeyboardResult>(result.data).text;
    // The name is synced, so the bookmark must be uploaded again.
    const bool previousSynced = bookmarks[renameIndex].synced;
    bookmarks[renameIndex].synced = false;
    rebuildBookmarkRowItems();
    if (!BookmarkFile::save(epubPath, bookmarks)) {
      LOG_ERR("EPB", "Failed to save bookmarks after rename");
      bookmarks[renameIndex].name = std::move(previousName);
      bookmarks[renameIndex].synced = previousSynced;
      rebuildBookmarkRowItems();
      showStorageUnavailable();
    }
    rebuildBookmarkRows();
    nav.requestSelection(std::min(nav.selected.load(), listCount() - 1));
    requestUpdate();
  });
}

void EpubReaderBookmarksActivity::showBookmarkActions() {
  const auto* row = bookmarkRow(nav.selected);
  if (!row || confirmPopup.isActive()) return;
  if (bookmarks[row->index].unverifiedOwnership) {
    openSelectedBookmark();
    return;
  }
  const StrId options[] = {StrId::STR_OPEN, StrId::STR_RENAME, StrId::STR_DELETE};
  confirmPopup.show(StrId::STR_BOOKMARKS, options, 3, 0, [this](const int idx) {
    if (idx == 0) {
      openSelectedBookmark();
    } else if (idx == 1) {
      startRename();
    } else if (idx == 2) {
      showDeleteConfirmation();
    }
  });
  requestUpdate();
}

void EpubReaderBookmarksActivity::showDeleteConfirmation() {
  const auto* row = bookmarkRow(nav.selected);
  if (!row || confirmPopup.isActive()) return;
  if (bookmarks[row->index].unverifiedOwnership) {
    openSelectedBookmark();
    return;
  }
  confirmingDelete = true;
  const char* options[] = {tr(STR_CANCEL), tr(STR_DELETE)};
  confirmPopup.show(tr(STR_CONFIRM_DELETE_BOOKMARK), options, 2, 0, [this](int idx) {
    confirmingDelete = false;
    if (idx == 1) {
      deleteSelectedBookmark();
    }
    requestUpdate();
  });
  requestUpdate();
}

#if FREEINK_CAP_TOUCH
void EpubReaderBookmarksActivity::swipeDelete(const int index) {
  nav.selected = index;
  showDeleteConfirmation();
}
#endif

void EpubReaderBookmarksActivity::deleteSelectedBookmark() {
  const auto* row = bookmarkRow(nav.selected);
  if (!row) return;
  RenderLock lock;
  closeRouting();
  const auto removedIndex = row->index;
  BookmarkEntry removed = std::move(bookmarks[removedIndex]);
  bookmarks.erase(bookmarks.begin() + removedIndex);
  if (!BookmarkFile::save(epubPath, bookmarks)) {
    LOG_ERR("EPB", "Failed to save bookmarks after delete");
    bookmarks.insert(bookmarks.begin() + removedIndex, std::move(removed));
    showStorageUnavailable();
    return;
  }

  if (bookmarks.empty()) {
    ActivityResult result;
    result.isCancelled = true;
    setResult(std::move(result));
    finish();
    return;
  }

  rebuildBookmarkRows();
  nav.requestSelection(std::min(nav.selected.load(), listCount() - 1));
  requestUpdate(true);
}

void EpubReaderBookmarksActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  // Content: the safe area minus the title band render() paints.
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight),
      static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
      static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height)), static_cast<int16_t>(safe.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  if (bookmarks.empty()) {
    screen.centeredText(tr(STR_NO_BOOKMARKS), screen.theme().bodyText);
    return;
  }

  if (bookmarkRows.empty()) {
    screen.centeredText(tr(STR_NO_MATCHING_BOOKMARKS), screen.theme().bodyText);
  }

  // This hint names a physical button, so omit it on touch boards.
  if (!mappedInput.hasTouch()) {
    const int helpLineHeight = renderer.getLineHeight(SMALL_FONT_ID);
    const fui::Rect band = screen.takeBottom(static_cast<int16_t>(helpLineHeight + metrics.verticalSpacing));
    GUI.drawHelpText(renderer, Rect{band.x, band.y + metrics.verticalSpacing, band.width, helpLineHeight},
                     tr(STR_HOLD_OPEN_FOR_ACTIONS));
  }

  fui::ListProps props;
  props.rowProvider = [](void* ctx, uint16_t index, fui::ListItem& item) {
    static_cast<const EpubReaderBookmarksActivity*>(ctx)->populateRow(index, item);
  };
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(listCount());
  props.action = ACTION_ROW;
  // Tap opens; long-press shows bookmark actions (physical buttons stay in loop()).
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  syncListViewport(screen, props);
#if FREEINK_CAP_TOUCH
  configureSwipeDelete(screen, props);
#endif
  screen.list(props);
}

void EpubReaderBookmarksActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto pageWidth = renderer.getScreenWidth();
  const auto orientation = renderer.getOrientation();
  // Landscape orientation: reserve a horizontal gutter for button hints.
  const bool isLandscapeCw = orientation == GfxRenderer::Orientation::LandscapeClockwise;
  const bool isLandscapeCcw = orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  // Inverted portrait: reserve vertical space for hints at the top.
  const bool isPortraitInverted = orientation == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterWidth = (isLandscapeCw || isLandscapeCcw) ? 40 : 0;
  // Landscape CW places hints on the left edge; CCW keeps them on the right.
  const int contentX = isLandscapeCw ? hintGutterWidth : 0;
  const int contentWidth = pageWidth - hintGutterWidth;
  const int contentY = isPortraitInverted ? 50 : 0;

  // Manual centering to honor content gutters.
  const int titleX =
      contentX + (contentWidth - renderer.getTextWidth(UI_12_FONT_ID, tr(STR_BOOKMARKS), EpdFontFamily::BOLD)) / 2;
  renderer.drawText(UI_12_FONT_ID, titleX, 15 + contentY, tr(STR_BOOKMARKS), true, EpdFontFamily::BOLD);

  renderUi();

  if (confirmPopup.processRender(renderer, mappedInput)) return;

  const auto confirmLabel = bookmarks.size() > 0 ? tr(STR_SELECT) : "";
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabel, tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  renderer.displayBuffer();
}
