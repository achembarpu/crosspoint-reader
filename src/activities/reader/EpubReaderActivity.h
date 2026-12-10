#pragma once

#include <Epub.h>
#include <Epub/Page.h>
#include <Epub/Section.h>
#include <HalMemory.h>

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

#include "BookTextSettings.h"
#include "BookmarkEntry.h"
#include "ChapterPosition.h"
#include "ClipSelectionActivity.h"
#include "EpubReaderMenuActivity.h"
#if FREEINK_DEVICE_PICCO
#include "PageRasterCache.h"
#endif
#include "LinkNoteTitle.h"
#include "ProgressFile.h"
#include "ProgressMapper.h"
#include "ReaderActivity.h"
#include "ReaderToolbarUi.h"
#include "components/OptionPopup.h"

class EpubReaderActivity final : public ReaderActivity {
#ifdef BOARD_HAS_PSRAM
  // Reused for this reader's lifetime; never consumes internal RAM.
  HalMemory::PsramBuffer grayPlanes;
  size_t grayPlaneCapacity = 0;
#endif
  std::shared_ptr<Epub> epub;
  std::unique_ptr<Epub::SyncMetadata> vocabularyMetadata;
  std::unique_ptr<Section> section = nullptr;
  int currentSpineIndex = 0;
  int nextPageNumber = 0;
  std::optional<uint16_t> pendingPageJump;
  std::string pendingAnchor;
  int cachedSpineIndex = 0;
  int cachedChapterTotalPageCount = 0;
  std::optional<uint32_t> cachedVisibleTextOffset;
  std::optional<uint32_t> currentPageVisibleOffset;
  std::optional<ProgressFile::ImagePosition> cachedImagePosition;
  std::optional<ProgressFile::ImagePosition> currentPageImagePosition;
  int currentImageSpineIndex = -1;
  int validatedLegacyImagePage = -1;
  int imageIdentitySpineIndex = -1;
  uint32_t imageIdentityCrc = 0;
  uint32_t imageIdentitySize = 0;
  int verifiedLegacyHtmlSpineIndex = -1;
  bool currentPageUnanchoredImage = false;
  bool cachedUnanchoredImage = false;
  uint8_t legacyProgress[11] = {};
  size_t legacyProgressSize = 0;
  bool legacyRebuildPending = false;
  std::optional<uint32_t> pendingOffsetJump;
  unsigned long lastPageTurnTime = 0UL;
  unsigned long pageTurnDuration = 0UL;
  int8_t pendingManualTurn = 0;
  bool pendingManualTurnTouch = false;
  bool pendingPercentJump = false;
  float pendingSpineProgress = 0.0f;
  bool pendingScreenshot = false;
  bool pendingSyncSaveError = false;
  bool pageReadFailed = false;
  bool imageProgressUnavailable = false;
  bool cacheClearExitPending = false;
  // Keep reader information available after generated metadata is cleared.
  std::unique_ptr<ScreenshotInfo> cacheClearExitInfo;
  bool skipNextButtonCheck = false;
  bool automaticPageTurnActive = false;
  bool showBookmarkMessage = false;
  bool bookmarkUnavailable = false;
  bool bookmarkLoadUnavailable = false;
  bool bookmarkStorageNoticePending = false;
  bool bookmarkRecoveredNoticePending = false;
  bool showDictionaryMessage = false;
  unsigned long dictionaryMessageTime = 0UL;
  bool showFontDamagedMessage = false;
  unsigned long fontDamagedMessageTime = 0UL;
  bool showClippingMessage = false;
  bool legacyClippingNoticePending = false;
  bool oversizedClippingNoticePending = false;
  StrId clippingMessage = StrId::STR_CLIPPING_SAVED;
  unsigned long clippingMessageTime = 0UL;
  bool currentPageBookmarked = false;
  int idlePrewarmSpine = -1;
  int idlePrewarmPage = -1;
  int idlePrewarmOffset = 0;
  bool idlePrewarmBackward = false;
  unsigned long lastRenderCompleteMs = 0;
#if FREEINK_DEVICE_PICCO
  // One in-progress idle render and five PSRAM-only completed pages.
  enum class RasterStage { None, Bw, GrayLsb, GrayMsb };
  static constexpr size_t RASTER_IDLE_MIN_FREE = 128 * 1024;
  static constexpr size_t RASTER_PREPARED_FREE_RESERVE = 80 * 1024;
  static constexpr size_t RASTER_PREPARED_BLOCK_RESERVE = 32 * 1024;
  PageRasterCache rasterCache;
  PageRasterCache::Entry* rasterPendingEntry = nullptr;
  std::unique_ptr<Page> rasterPendingPage;
  std::unique_ptr<Page> rasterPreparedPage;
  int rasterPreparedPageNumber = -1;
  RasterStage rasterStage = RasterStage::None;
  int rasterBasePage = -1;
  int rasterSpine = -1;
  uint32_t rasterLayoutSignature = 0;
  uint8_t rasterOrientation = 0;
  uint8_t rasterParagraphIndent = 0;
  uint8_t rasterAntiAliasing = 0;
  uint8_t rasterInverted = 0;
  bool rasterAttemptedNext = false;
  bool rasterAttemptedCurrent = false;
  void invalidateRasterCache();
  void synchronizeRasterSettings();
  void idleRasterTick();
#endif
  bool bookmarkRemoved = false;
  std::vector<BookmarkEntry> cachedBookmarks;
  bool recentsEntryRemoved = false;
  unsigned long bookmarkMessageTime = 0UL;
  bool pendingReadFolderMove = false;

  // Toolbar reader menu: drawn over the page instead of the full-screen list. Select opens the
  // Toolbar; its tools open the Contents/Text/More bottom-sheet panels.
  enum class Overlay { None, Toolbar, Contents, Text, FontFamily, More };
  // Written by the loop task and read by the render task, which paints the
  // overlay as soon as it sees it open.
  std::atomic<Overlay> overlay{Overlay::None};
  int focusedTool = 0;  // toolbar tool focus: 0=Contents, 1=Text, 2=More
  int panelIndex = 0;   // selected row within the active panel
  // Panel list navigation: a tap steps one row, a hold jumps PANEL_HOLD_STEP rows in one go
  // (a contents list runs to hundreds of chapters). One jump per hold, not a repeat -- every
  // step repaints the panel, so repeating is bounded by the e-ink refresh anyway and reads as
  // sluggish. True once a hold has jumped, so the release that ends it is swallowed.
  static constexpr unsigned long PANEL_HOLD_MS = 1500;
  static constexpr int PANEL_HOLD_STEP = 10;
  bool panelHoldJumped = false;
  // Whether the panel draws its cursor row. Button boards always do; touch
  // boards only once a button has moved it, so a tapped row is not left inverted.
  bool panelCursorShown = false;
  // FreeInkUI chrome + tap targets for the overlay; created when it opens,
  // released when it closes.
  std::unique_ptr<ReaderToolbarUi> toolbarUi;
  // Modal option picker over the panel (same component the Settings screens
  // use), for enum rows: font size / line spacing / alignment / orientation /
  // auto page turn. Toggle rows stay one-tap toggles, as in Settings.
  OptionPopup overlayPopup;
  // True while a clean-page snapshot (renderer.storeBwBuffer) backs the open
  // overlay, letting panel->toolbar steps restore the page without a full
  // re-render. Discarded on close / whenever the page under the overlay changes.
  bool overlayPageStored = false;
  // Counts the overlay paints renderBook() makes after rendering a page. It
  // tells openOverlay() that the render task painted the overlay it was
  // opening while it waited for the RenderLock.
  std::atomic<uint32_t> overlayPaintsAfterRender{0};
  // A background build step lent the framebuffer: it came back white while the panel still shows the
  // page. Until renderBook() redraws, nothing may be painted straight onto it. Set by the loop task,
  // cleared by the render task.
  std::atomic<bool> pageBufferStale{false};
  // True while a deferred overlay chrome refresh (pushOverlayRefresh) may still
  // be running on the panel. settleOverlayRefresh() must run before the
  // framebuffer is touched or another differential refresh is pushed.
  bool overlayRefreshPending = false;
  void pushOverlayRefresh();
  void settleOverlayRefresh();
  int autoTurnOption = 0;  // current auto page-turn rate index (More panel)
  std::vector<EpubReaderMenuActivity::MenuItem> moreItems;
  std::string bookSearchQuery;
  BookTextSettings bookText;
  bool bookTextAvailable = true;
  EpubReaderMenuActivity::MenuAction selectedMenuAction = EpubReaderMenuActivity::MenuAction::SELECT_CHAPTER;

  // Footnote support
  Page::Footnotes currentPageFootnotes;
  Page::Links currentPageLinks;
  int currentPageLinkMarginLeft = 0;
  int currentPageLinkMarginTop = 0;
  struct SavedPosition {
    int spineIndex;
    int pageNumber;
  };
  static constexpr int MAX_FOOTNOTE_DEPTH = 3;
  SavedPosition savedPositions[MAX_FOOTNOTE_DEPTH] = {};
  int footnoteDepth = 0;
  // The back-stack outlives the reader (sleep, home) in links.bin so Back
  // still returns to where a followed link was tapped.
  void saveLinkStack() const;
  void loadLinkStack();

  uint16_t buildViewportWidth = 0;
  uint16_t buildViewportHeight = 0;
  bool partialRebuildStartFailed = false;

  int lastSavedSpineIndex = -1;
  int lastSavedPage = -1;
  int lastSavedPageCount = -1;
  std::optional<uint32_t> lastSavedVisibleTextOffset;
  std::optional<ProgressFile::ImagePosition> lastSavedImagePosition;

  static constexpr int BUILD_PAGES_PER_CHUNK = 8;
  static constexpr int BACKGROUND_BUILD_PAGES_PER_TICK = 2;
  static constexpr size_t BACKGROUND_BUILD_MIN_FREE_HEAP = 32 * 1024;
  static constexpr size_t BACKGROUND_BUILD_MIN_MAX_ALLOC = 16 * 1024;
  // Requires the render lock; heap admission is checked separately by the build tick.
  bool backgroundBuildWanted() const;
  bool buildTickHeapGate();
  bool buildHeapPaused = false;
  // One bounded build step on the loop task, in a frame whose input did nothing. Lays out about
  // BACKGROUND_BUILD_PAGES_PER_TICK pages (one 1 KB parse step may add more) and hands the loop
  // back as soon as a button is down, so a short press is seen before more pages are built.
  // Returns true if a repaint was requested (caller should skip idle prewarm for this frame).
  bool backgroundBuildTick();
  void idlePrewarmTick();
  bool anyButtonPressed() const;
  bool hasPendingReaderInput() const;
  // A background build failed in this spine. The error would likely recur, so from then on the
  // spine is built only as far as the reader goes; pages from earlier build steps stay readable.
  int backgroundBuildFailedSpine = -1;
  // Bluetooth page turner: every chapter build stops the radio until the chapter is built and its
  // page is shown. False: the radio still holds or is taking the heap, and the build must not run.
  std::atomic<bool> radioReleasedForBuild{false};
  bool makeRoomForChapterBuild();
  static constexpr uint32_t BUILD_ROOM_WAIT_MS = 5000;
  static constexpr uint32_t BUILD_ROOM_STEP_MS = 50;
  bool inputOverPage() const override { return overlay != Overlay::None || ReaderActivity::inputOverPage(); }
  // "Connecting Bluetooth…" or "Bluetooth failed" in place of the status bar title.
  mutable LinkNoteTitle linkNoteTitle;
  static constexpr size_t RENDER_MIN_FREE_HEAP = 24 * 1024;
  static constexpr int PARTIAL_REBUILD_START_MARGIN = 15;
  static constexpr int BUILD_POPUP_PAGE_THRESHOLD = 20;
  static constexpr size_t BUILD_POPUP_BYTE_THRESHOLD = 96 * 1024;
  static constexpr unsigned long BUILD_POPUP_DEADLINE_MS = 1000;
  bool buildPopupPending = false;
  void showBuildPopup(GfxRenderer& renderer, int& pagesUntilFullRefresh);
  bool applyDeferredReposition();
  void clearDeferredReposition(bool retainImage = false);
  bool pageTurnLocked(bool isForward);  // Caller holds RenderLock.
  void rememberCurrentContentOffset();
  bool saveProgress(int spineIndex, int currentPage, int pageCount);
  void jumpToPercent(int percent);
  void openPageSelection();
  void releaseSectionForChild();  // Caller holds the render lock.
  void openChapterSelection(std::optional<std::string> filter = std::nullopt);
  enum class SearchMode { ChapterTitles, BookBeginning, CurrentPage, NextPage, PreviousPage };
  void openSearchKeyboard(SearchMode mode, std::string selection = {});
  void startBookSearch(const std::string& query, SearchMode mode);
  void onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action);
  int currentTocIndex(bool* fallbackAnchorAhead = nullptr) const;
  // Live section position, or the values cached before a child screen
  // released the section.
  ChapterPosition chapterPosition() const;
  int bookPercentFor(const ChapterPosition& position) const;
  void openReaderMenu();
  // Toolbar reader menu (see Overlay above).
  bool usesToolbarMenu() const;
  void openOverlay(Overlay target);
  bool closeOverlayToPage();
  void discardOverlayPage();
  void handleOverlayInput();
  void renderOverlay();
  std::string currentChapterTitle() const;
  // Text panel rows (font, size, line spacing, alignment, focus reading).
  int textRowOffset() const;
  std::string textRowName(int row) const;
  std::string textRowValue(int row) const;
  void showTextRowPopup(int row);
  // Persist + re-paginate + re-render under the open panel (live preview).
  const ReaderTextSettings& textSettings() const;
  ReaderRenderSpec readerTextRenderSpec(uint16_t width, uint16_t height) const;
  void toggleBookTextScope();
  void showTextSaveFailure();  // Caller holds the render lock.
  void applyTextSettingLive(ReaderTextSettings updated);
  void paintOverlayPopup();
  // Persist the reader text settings, (re)load the selected SD font, and
  // re-paginate the current chapter so changes apply without re-opening the book.
  // More panel rows.
  void buildMoreActions();
  std::string moreRowName(int row) const;
  std::string moreRowValue(int row) const;
  void activateMoreRow(int row);
  void openFootnoteSelect(bool reopenMenuOnCancel);
  void openDictionaryWordSelect();
  // Selection to restore when returning from a dictionary lookup.
  ClipSelectionActivity::Selection pendingLookupSelection;
  ClipSelectionActivity::Selection lookupReturnSelection;
  void startClipSelection(int initialX = -1, int initialY = -1,
                          ClipSelectionActivity::Mode mode = ClipSelectionActivity::Mode::Clip);
  int clippingAtPoint(const Page& page, int x, int y) const;
  void openClippings();
  void applyProgressChange(const ProgressChangeResult& progress, bool saveOrigin = false);
  void jumpToAdjacentBookmark(bool forward);
  bool launchKOReaderSync();
  unsigned long confirmLongPressThreshold() const;
  void toggleAutoPageTurn(uint8_t selectedPageTurnOption);
  void loadCachedBookmarks();
  void addBookmark();
  void updateBookmarkFlag();

  void navigateToHref(const std::string& href, bool savePosition = false);
  void rememberLinkPosition();  // Caller holds the render lock.
  void restoreSavedPosition();

  void renderContents(const Page& page, int orientedMarginTop, int orientedMarginRight, int orientedMarginBottom,
                      int orientedMarginLeft, const uint8_t* cachedPixels);
  bool drawClippingHighlights(const Page& page, int fontId, int orientedMarginTop, int orientedMarginLeft) const;
  void renderStatusBar(std::optional<std::string>* chapterTitle = nullptr) const;
  void applyOrientation(uint8_t orientation);
  void applyInitialOrientation() override;
  // A child can change orientation while the reader is stacked; returning
  // does not call onEnter(), so the reader checks for drift before rendering.
  uint8_t appliedOrientation = 0;

  // Modal shown when a protected book refuses to open (loan expired /
  // date unverified); OK exits, "Sync time" (when offered) verifies the
  // clock over Wi-Fi and reopens the book.
  OptionPopup loadFailurePopup;
  // Protection error captured by loadBook() for handleLoadFailure(); the
  // failed Epub itself does not outlive loadBook().
  std::string loadProtectionError;
  bool loadProgressError = false;

  bool loadBook() override;
  bool handleLoadFailure() override;
  // Wi-Fi join + SNTP for a loan whose date could not be verified, then a
  // clean re-open of the book.
  void beginLoanTimeSync();
  std::string getBookTitle() const override { return epub ? epub->getTitle() : ""; }
  std::string getBookAuthor() const override { return epub ? epub->getAuthor() : ""; }
  std::string getBookThumbBmpPath() const override { return epub ? epub->getThumbBmpPath() : ""; }
  int getProgressBasisPoints() const override;
  // On the book's last page, with its chapter fully laid out (a partial layout's page total is an estimate).
  bool onLastPageOfBook() const;
  // The book percent at the end of the current page: as the status bar and toolbar show it.
  int pageEndPercent() const;
  void renderBook() override;
  void onEndOfBookRendered() override;

 public:
  explicit EpubReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                              bool allowFastInitialRefresh)
      : ReaderActivity("EpubReader", renderer, mappedInput, std::move(bookPath), allowFastInitialRefresh) {}
  ~EpubReaderActivity() override;
#if FREEINK_DEVICE_PICCO
  void onExit() override;
  void releaseRebuildableResources() override;
#endif

  void loop() override;
  void prepareForSleep() override;
  void render(RenderLock&& lock) override;
  void prepareForQuickSettings() override;
  void openReaderMenuFromQuickSettings() override;

  bool pageTurn(bool isForward) override;
  bool skipPages(int amount) override;
  bool remoteShortcut(bool readerMenu) override;
  bool isAtEndOfBook() const override;
  void onReturnFromEndOfBook() override;

  bool skipLoopDelay() override;
  // Auto page turn is reading without input, so it must not trip the sleep timeout.
  bool preventAutoSleep() override { return automaticPageTurnActive; }

  ScreenshotInfo getScreenshotInfo() const override;
  CrossPointPosition getCurrentPosition() const;
};
