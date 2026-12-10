#include "EpubReaderActivity.h"

#include <BlePageTurner.h>
#include <Epub/LegacyImageSource.h>
#include <Epub/Page.h>
#include <Epub/blocks/TextBlock.h>
#include <FontCacheManager.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <TrustedTime.h>
#include <esp_rom_crc.h>
#include <esp_system.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <tuple>

#include "../../util/BookmarkFile.h"
#include "BookFontSystem.h"
#include "BookmarkDestination.h"
#include "BookmarkEntry.h"
#include "ChapterBuildGate.h"
#include "ClipSelectionActivity.h"
#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "DictionaryWordSelectActivity.h"
#include "EpubReaderBookmarksActivity.h"
#include "EpubReaderChapterSelectionActivity.h"
#include "EpubReaderClippingListActivity.h"
#include "EpubReaderFootnoteSelectActivity.h"
#include "EpubReaderPercentSelectionActivity.h"
#include "EpubReaderSearchActivity.h"
#include "EpubReaderUtils.h"
#include "KOReaderCredentialStore.h"
#include <Txt.h>

#include "KOReaderSyncActivity.h"
#include "MappedInputManager.h"
#include "ProgressMapper.h"
#include "QrDisplayActivity.h"
#include "QueuedTurns.h"
#include "ReaderActivity.h"
#include "ReaderFontSizes.h"
#include "ReaderLineSpacing.h"
#include "ReaderToolbarUi.h"
#include "ReaderUtils.h"
#include "RecentBooksStore.h"
#include "SdCardFont.h"
#include "SdCardFontSystem.h"
#include "activities/settings/TextSettingsActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "clippings/ClippingText.h"
#include "clippings/ClippingsManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "sync/SyncEngine.h"
#include "network/BookMoveJournal.h"
#include "util/BookCacheUtils.h"
#include "util/BookmarkUtil.h"
#include "util/ButtonNavigator.h"
#include "util/ScreenshotUtil.h"
#include "util/TaskWatchdog.h"

namespace {
// The X4 Pro and X4 Classic carry the X4's panel but sit outside isXteinkDevice()
// (that helper also gates power management). Overlay refresh choices are per-panel:
// this family runs the grayscale anti-aliasing pass, so chrome painted over a
// fresh page needs the HALF ghost-cleanup and closing re-renders the page.
bool xteinkClassPanel() {
  return gpio.isXteinkDevice() || BoardConfig::isX4Pro() || BoardConfig::isX4Classic() || BoardConfig::isEegoA4();
}

constexpr int PAGE_TURN_RATES[] = {1, 1, 3, 6, 12};
constexpr float bookmarkProgressEpsilon = 0.0001f;
constexpr int CLIP_SELECTION_PAGE_WINDOW = 3;

// Word i's font: headings and CSS font-size runs can differ from the section font.
int clippingWordFont(const GfxRenderer& renderer, const int fontId, const TextBlock& block, const uint16_t i) {
  return TextBlock::renderFontId(renderer, block.wordFontId(i, fontId), fontId);
}

Rect clippingWordRect(const GfxRenderer& renderer, const int fontId, const PageLine& line, const uint16_t i,
                      const int top, const int left, const int wordWidth) {
  const auto& block = line.getBlock();
  const int wordFont = clippingWordFont(renderer, fontId, *block, i);
  const char* text = block->wordText(i);
  const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
  const int skipX =
      clippingText::hasEmSpacePrefix(text) ? renderer.getTextAdvanceX(wordFont, "\xe2\x80\x83", style) : 0;
  int width = wordWidth - skipX;
  if (i + 1 < block->wordCount() && block->wordXpos(i + 1) > block->wordXpos(i)) {
    width = std::min(width, static_cast<int>(block->wordXpos(i + 1) - block->wordXpos(i) - skipX));
  }
  const int lineFont = TextBlock::renderFontId(renderer, block->blockFontId(fontId), fontId);
  return Rect{left + line.xPos + block->wordXpos(i) + skipX,
              top + line.yPos + block->getRubyShift(renderer.getFontAscenderSize(lineFont)) +
                  block->wordYOffset(renderer, fontId, i),
              width, renderer.getLineHeight(wordFont)};
}

int clampPercent(int percent) {
  if (percent < 0) {
    return 0;
  }
  if (percent > 100) {
    return 100;
  }
  return percent;
}

constexpr char READ_FOLDER[] = "/read";

bool isInReadFolder(const std::string& path) {
  constexpr size_t n = sizeof(READ_FOLDER) - 1;
  return path.size() > n && path.compare(0, n, READ_FOLDER) == 0 && path[n] == '/';
}

struct ProgressRange {
  float start;
  float end;
};

ProgressRange getPageProgressRange(const std::shared_ptr<Epub>& epub, const int spineIndex, const int page,
                                   const int pageCount) {
  if (pageCount <= 1) {
    return {epub->calculateProgress(spineIndex, 0.0f), epub->calculateProgress(spineIndex, 1.0f)};
  }

  const float step = 1.0f / static_cast<float>(pageCount - 1);
  const float anchor = std::clamp(static_cast<float>(page) * step, 0.0f, 1.0f);
  const float start = std::max(0.0f, anchor - (step * 0.5f));
  const float end = std::min(1.0f, anchor + (step * 0.5f));
  return {epub->calculateProgress(spineIndex, start), epub->calculateProgress(spineIndex, end)};
}

bool bookmarkMatchesProgress(const BookmarkEntry& bookmark, const int spineIndex, const int page, const int pageCount,
                             const ProgressRange& pageRange,
                             const std::optional<ProgressFile::ImagePosition>& image,
                             const std::optional<uint16_t>& anchoredPage) {
  if (bookmark.unverifiedOwnership || bookmark.malformedImagePosition) return false;
  if (bookmark.hasImagePosition) {
    return image && bookmark.computedSpineIndex == spineIndex &&
           bookmark.imageSourceOffset == image->sourceOffset && bookmark.imageOccurrence == image->occurrence &&
           bookmark.imageChapterCrc == image->chapterCrc && bookmark.imageChapterSize == image->chapterSize;
  }
  if (bookmark.verifiedTextPosition) {
    return !image && bookmark.computedSpineIndex == spineIndex && anchoredPage && *anchoredPage == page;
  }
  if (bookmark.computedSpineIndex == spineIndex && bookmark.computedChapterPageCount == pageCount &&
      bookmark.computedChapterProgress == page) {
    return true;
  }

  const float bookmarkProgress = std::clamp(bookmark.percentage, 0.0f, 1.0f);
  return bookmarkProgress + bookmarkProgressEpsilon >= pageRange.start &&
         bookmarkProgress - bookmarkProgressEpsilon <= pageRange.end;
}

std::string buildReadFolderDestination(const std::string& srcPath) {
  const size_t lastSlash = srcPath.rfind('/');
  const std::string filename = (lastSlash != std::string::npos) ? srcPath.substr(lastSlash + 1) : srcPath;

  Storage.mkdir(READ_FOLDER);
  std::string dstPath = std::string(READ_FOLDER) + "/" + filename;
  if (!Storage.exists(dstPath.c_str())) {
    return dstPath;
  }

  const size_t dotPos = filename.rfind('.');
  const std::string base = (dotPos != std::string::npos) ? filename.substr(0, dotPos) : filename;
  const std::string ext = (dotPos != std::string::npos) ? filename.substr(dotPos) : "";
  int suffix = 2;
  do {
    dstPath = std::string(READ_FOLDER) + "/" + base + " (" + std::to_string(suffix) + ")" + ext;
    suffix++;
  } while (Storage.exists(dstPath.c_str()) && suffix < 100);
  return dstPath;
}

void moveFinishedBookToReadFolder(const std::string& source, const std::string& destination) {
  const auto result = bookmove::move(source, destination);
  if (result == bookmove::Result::RecoveryRequired) {
    ESP.restart();
  } else if (result != bookmove::Result::Moved) {
    LOG_ERR("ERS", "Could not move finished book to /Read: %s", source.c_str());
  } else {
    syncEngine::sleepBookMoved(source, destination);
  }
}

// A button contact is closed right now. Reads the Xteink ADC ladder, power pin, and T5S3 expander
// key only; on other boards a press stops the build once the loop has debounced it.
bool buttonContactClosed() { return gpio.rawInputActive(); }

struct ReaderIdleSlice {
  static constexpr uint32_t DURATION_MS = 12;
  static constexpr uint32_t INPUT_POLL_MS = 2;
  uint32_t started = millis();
  mutable uint32_t lastPoll = started - INPUT_POLL_MS;

  static bool shouldYield(const void* context) {
    const auto& slice = *static_cast<const ReaderIdleSlice*>(context);
    const uint32_t now = millis();
    if (now - slice.started >= DURATION_MS) return true;
    // Probe without advancing the main loop's debounce or touch state.
    if (now - slice.lastPoll < INPUT_POLL_MS) return false;
    slice.lastPoll = now;
    return buttonContactClosed();
  }
};

// Only single-page selections can be restored: the reader moves to the end page
// after a clipping, so a multi-page range can no longer be mapped back.
ClipSelectionActivity::Selection lookupReturnSelectionFor(const ClippingResult& clipping) {
  if (clipping.startPageOffset != clipping.endPageOffset) return {};
  // The restored cursor lands on lastWord, so make that the end the user was extending.
  if (clipping.cursorAtStart) return {0, 0, clipping.endWordIndex, clipping.startWordIndex, true};
  return {0, 0, clipping.startWordIndex, clipping.endWordIndex, true};
}

}  // namespace

#if FREEINK_DEVICE_PICCO
void EpubReaderActivity::onExit() {
  invalidateRasterCache();
  ReaderActivity::onExit();
}

void EpubReaderActivity::releaseRebuildableResources() {
  invalidateRasterCache();
#if defined(SIMULATOR)
  LOG_DBG("ERS", "Page raster: released for child activity");
#endif
}
#endif

EpubReaderActivity::~EpubReaderActivity() {
  ImageBlock::setExtractor(nullptr, nullptr);
  // ActivityManager destroys activities with its RenderLock already held;
  // taking another here self-deadlocks (renderingMutex is non-recursive).
  settleOverlayRefresh();
  discardOverlayPage();  // free the overlay's page snapshot if one is held
  // A radio still stopped for this book's build may start again in the next one.
  if (radioReleasedForBuild.load()) bleturner::afterPaint();

  if (footnoteDepth > 0 && epub) saveLinkStack();

  section.reset();
  if (bookText.enabled && (bookText.values.fontPointSize != SETTINGS.fontPointSize ||
                           strcmp(bookText.values.sdFontFamilyName, SETTINGS.sdFontFamilyName) != 0)) {
    sdFontSystem.ensureLoaded(renderer);
  }
  CLIPPINGS.unload();
#if CROSSPOINT_VECTOR_FONTS
  bookFontSystem.close();  // holds a reference to epub
#endif
  if (pendingReadFolderMove && epub) {
    const std::string srcPath = epub->getPath();
    const std::string dstPath = buildReadFolderDestination(srcPath);
    epub.reset();
    moveFinishedBookToReadFolder(srcPath, dstPath);
  } else {
    epub.reset();
  }
}

bool EpubReaderActivity::loadBook() {
  loadProgressError = false;
  auto loadedEpub = makeUniqueNoThrow<Epub>(bookPath, "/.crosspoint");
  if (!loadedEpub) {
    LOG_ERR("ERS", "Failed to allocate EPUB object");
    return false;
  }

  const bool uncached = !Storage.exists((loadedEpub->getCachePath() + "/book.bin").c_str());
  if (uncached) {
    disableFastInitialRefresh();
    GUI.drawPopup(renderer, tr(STR_INDEXING));
  }

  bool loaded;
  {
    std::optional<GfxRenderer::FrameBufferLoan> loan;
    if (uncached) loan.emplace(renderer);
    loaded = loadedEpub->load();
  }
  if (!loaded) {
    // Surfaced by handleLoadFailure() as a dialog; loadedEpub dies with this
    // scope, so carry the reason out in a member.
    loadProtectionError = loadedEpub->getProtectionError();
    LOG_ERR("ERS", "Failed to load EPUB%s%s", loadProtectionError.empty() ? "" : ": ", loadProtectionError.c_str());
    return false;
  }
  loadedEpub->setupCacheDir();
  uint8_t data[ProgressFile::EPUB_IMAGE_PROGRESS_SIZE];
  size_t dataSize = 0;
  const auto progressResult = ProgressFile::read(loadedEpub->getCachePath(), data, dataSize);
  if (progressResult == ProgressFile::ReadResult::IoError) {
    LOG_ERR("ERS", "Could not safely read progress; leaving the saved position unchanged");
    loadProgressError = true;
    return false;
  }

  epub = std::move(loadedEpub);
  vocabularyMetadata.reset();
#if CROSSPOINT_VECTOR_FONTS
  bookFontSystem.open(epub, renderer);
#endif
  bookTextAvailable = bookText.load(epub->getCachePath());
  if (!bookTextAvailable) LOG_ERR("ERS", "Book text settings unavailable");
  if (bookText.enabled) sdFontSystem.ensureLoaded(renderer, bookText.values);

  ImageBlock::clearRenderFailures();
  ImageBlock::setExtractor(epub.get(), [](void* ctx, const char* src, const char* dest) {
    return static_cast<Epub*>(ctx)->extractItemToFile(src, dest);
  });

  bool restoredProgress = false;
  if (progressResult == ProgressFile::ReadResult::Loaded) {
    if (dataSize < sizeof(legacyProgress) ||
        (dataSize == sizeof(legacyProgress) && data[10] == ProgressFile::EPUB_PAGE_PROGRESS_MARKER)) {
      std::memcpy(legacyProgress, data, dataSize);
      legacyProgressSize = dataSize;
    }
    restoredProgress = true;
    currentSpineIndex = data[0] + (data[1] << 8);
    nextPageNumber = data[2] + (data[3] << 8);
    if (nextPageNumber == UINT16_MAX) {
      LOG_DBG("ERS", "Ignoring stale last-page sentinel from progress cache");
      nextPageNumber = 0;
    }
    cachedSpineIndex = currentSpineIndex;
    LOG_DBG("ERS", "Loaded cache: %d, %d", currentSpineIndex, nextPageNumber);
    if (dataSize == 6) {
      cachedChapterTotalPageCount = data[4] + (data[5] << 8);
    } else if (dataSize >= 10) {
      cachedChapterTotalPageCount = data[4] + (data[5] << 8);
      if (dataSize != ProgressFile::EPUB_TEXT_PROGRESS_SIZE || data[10] != ProgressFile::EPUB_PAGE_PROGRESS_MARKER) {
        cachedVisibleTextOffset = static_cast<uint32_t>(data[6]) | (static_cast<uint32_t>(data[7]) << 8) |
                                  (static_cast<uint32_t>(data[8]) << 16) | (static_cast<uint32_t>(data[9]) << 24);
      }
    }
    if (dataSize == ProgressFile::EPUB_IMAGE_PROGRESS_SIZE) {
      const auto read32 = [&data](size_t index) {
        return static_cast<uint32_t>(data[index]) | (static_cast<uint32_t>(data[index + 1]) << 8) |
               (static_cast<uint32_t>(data[index + 2]) << 16) | (static_cast<uint32_t>(data[index + 3]) << 24);
      };
      cachedImagePosition = ProgressFile::ImagePosition{read32(11), read32(15), read32(19), read32(23)};
      uint32_t crc = 0, size = 0;
      TaskWatchdogYield watchdog;
      if (currentSpineIndex >= epub->getSpineItemsCount() ||
          !epub->getItemContentIdentity(
              epub->getSpineItem(currentSpineIndex).href, crc, size,
              [](void* context) { static_cast<TaskWatchdogYield*>(context)->tick(); }, &watchdog) ||
          crc != cachedImagePosition->chapterCrc || size != cachedImagePosition->chapterSize) {
        LOG_ERR("ERS", "Image progress does not match its source chapter; preserving saved progress");
        loadProgressError = true;
        imageProgressUnavailable = true;
        pageReadFailed = true;
        ImageBlock::setExtractor(nullptr, nullptr);
        epub.reset();
        return false;
      }
      imageIdentitySpineIndex = currentSpineIndex;
      imageIdentityCrc = crc;
      imageIdentitySize = size;
    }
  }

  // Only a book with no saved position starts at the text reference; a reader
  // who paged back into spine 0 stays there.
  if (!restoredProgress && currentSpineIndex == 0) {
    int textSpineIndex = epub->getSpineIndexForTextReference();
    if (textSpineIndex != 0) {
      currentSpineIndex = textSpineIndex;
      cachedVisibleTextOffset.reset();
      LOG_DBG("ERS", "Opened for first time, navigating to text reference at index %d", textSpineIndex);
    }
  }

  // A finished book reopens on its last page.
  if (isAtEndOfBook()) onReturnFromEndOfBook();

  loadLinkStack();
  loadCachedBookmarks();
  bookmarkStorageNoticePending = bookmarkLoadUnavailable;
  if (!CLIPPINGS.loadForBook(epub->getPath(), epub->getTitle(), epub->getAuthor(), "epub")) {
    LOG_ERR("CLIP", "Failed to load clippings for %s", epub->getPath().c_str());
  }
  oversizedClippingNoticePending = CLIPPINGS.hasOversizedLegacyText();
  legacyClippingNoticePending = false;
  for (size_t i = 0; i < CLIPPINGS.clippingCount(); ++i) {
    const auto* clipping = CLIPPINGS.clippingAt(i);
    if (clipping && (clipping->startOffset == UINT32_MAX || clipping->endOffset == UINT32_MAX)) {
      legacyClippingNoticePending = true;
      break;
    }
  }
  return true;
}

ChapterPosition EpubReaderActivity::chapterPosition() const {
  if (section) return {section->currentPage, section->estimatedTotalPages()};
  return {nextPageNumber, cachedChapterTotalPageCount};
}

int EpubReaderActivity::bookPercentFor(const ChapterPosition& position) const {
  if (!epub || epub->getBookSize() == 0 || !position.hasTotal()) return 0;
  // The page index can run past the chapter's estimated total while it is still
  // building, so the fraction is clamped before the cast.
  const float fraction = epub->calculateProgress(currentSpineIndex, position.chapterFraction());
  return static_cast<int>(std::clamp(fraction, 0.0f, 1.0f) * 100.0f + 0.5f);
}

void EpubReaderActivity::openReaderMenu() {
  pendingManualTurn = 0;
  if (usesToolbarMenu()) {
    // Reached from a child activity's result handler (footnotes, bookmarks,
    // go-to-percent... cancelled back to the menu), so the framebuffer holds
    // that screen, not the page: re-render the page and let renderBook() put
    // the toolbar on top. The in-reader fast path is openOverlay().
    {
      RenderLock lock;
      overlay = Overlay::Toolbar;
      focusedTool = 0;
      panelHoldJumped = false;
      panelCursorShown = !mappedInput.hasTouch();
      if (!toolbarUi) toolbarUi = std::make_unique<ReaderToolbarUi>(renderer);
      toolbarUi->begin();
      discardOverlayPage();
    }
    requestUpdate();
    return;
  }
  // Child screens (chapter list, text settings) release the section to free its
  // pagination buffers; chapterPosition() covers that with the cached position.
  const ChapterPosition position = chapterPosition();
  const int bookProgressPercent = bookPercentFor(position);

  startActivityForResult(
      std::make_unique<EpubReaderMenuActivity>(
          renderer, mappedInput, epub->getTitle(), position.displayPage(), position.totalPages, bookProgressPercent,
          SETTINGS.orientation, !currentPageFootnotes.empty(), !cachedBookmarks.empty(), CLIPPINGS.hasClippings(),
          epub->getTocItemsCount() > 0, !bookSearchQuery.empty(), selectedMenuAction),
      [this](const ActivityResult& result) {
        const auto& menu = std::get<MenuResult>(result.data);

        if (SETTINGS.orientation != menu.orientation) {
          applyOrientation(menu.orientation);
        }

        toggleAutoPageTurn(menu.pageTurnOption);
        if (!result.isCancelled) {
          onReaderMenuConfirm(static_cast<EpubReaderMenuActivity::MenuAction>(menu.action));
        }
      });
}

// Runs on the render task, under its lock, right before every chapter build. The page turner's
// radio holds about 50 KB while it runs, and no heap figure taken before a build tells whether the
// build fits next to it (X3: with the radio up, 55 KB free and a 47 KB block, a 6 KB chapter ran
// out of memory). So the radio stops for every build and starts again once the chapter is built
// and its page is shown. A radio that did not stop within the module's 3 s, or a start still
// settling, usually lets go soon after: the build waits up to BUILD_ROOM_WAIT_MS more, then is
// refused rather than run next to it. The stop finishes on the main loop (the module's tick) and
// the start on its own task; neither needs the render lock this task holds.
bool EpubReaderActivity::makeRoomForChapterBuild() {
#if FREEINK_DEVICE_PICCO
  invalidateRasterCache();
#endif
  bool asked = false;
  const auto roomMade = [this, &asked] {
    // The first ask stops the radio. A later one asks again only once a start that was still
    // settling has left the radio up.
    if (!radioReleasedForBuild.load() && (!asked || !bleturner::status().starting)) {
      radioReleasedForBuild = bleturner::beforeChapterBuild() != bleturner::BuildRelease::NotHeld;
    }
    asked = true;
    return chapterBuildMayRun(bleturner::status());
  };
  const auto nowMs = [] { return static_cast<uint32_t>(millis()); };
  const auto nap = [](const uint32_t ms) { delay(ms); };
  if (waitForBuildRoom(roomMade, nowMs, nap, BUILD_ROOM_WAIT_MS, BUILD_ROOM_STEP_MS)) return true;
  LOG_ERR("ERS", "Bluetooth radio still holds the heap after %u ms; chapter build refused",
          static_cast<unsigned>(BUILD_ROOM_WAIT_MS));
  return false;
}

bool EpubReaderActivity::buildTickHeapGate() {
  // The heap the build's malloc and new draw from. With PSRAM, small requests fall back to it once internal
  // RAM runs out, so internal RAM alone paused builds for good (OnePage). Without PSRAM both are the same.
  const auto heap = HalMemory::getDefaultHeap();
  const bool paused =
      heap.freeBytes < BACKGROUND_BUILD_MIN_FREE_HEAP || heap.largestBlockBytes < BACKGROUND_BUILD_MIN_MAX_ALLOC;
  if (paused && !buildHeapPaused) {
    LOG_DBG("ERS", "Background build paused: heap free=%u largest=%u", static_cast<unsigned>(heap.freeBytes),
            static_cast<unsigned>(heap.largestBlockBytes));
  }
  buildHeapPaused = paused;
  return !buildHeapPaused;
}

void EpubReaderActivity::showBuildPopup(GfxRenderer& renderer, int& pagesUntilFullRefresh) {
  if (!buildPopupPending || !renderer.hasFrameBuffer()) return;
  GUI.drawPopup(renderer, tr(STR_INDEXING));
  pagesUntilFullRefresh = 1;
  buildPopupPending = false;
}

// Debounced state of every button. Covers the frame between a raw release and its debounced
// release edge, which would otherwise run a build step before the page turn.
bool EpubReaderActivity::anyButtonPressed() const {
  using Button = MappedInputManager::Button;
  for (const Button button :
       {Button::Back, Button::Confirm, Button::Left, Button::Right, Button::Up, Button::Down, Button::Power}) {
    if (mappedInput.isPressed(button)) return true;
  }
  return false;
}

bool EpubReaderActivity::hasPendingReaderInput() const {
  int touchX = 0, touchY = 0;
  return gpio.wasAnyPressed() || gpio.wasAnyReleased() || mappedInput.hasRemoteClick() ||
         mappedInput.homeButtonAction() != HomeButtonAction::Ignore ||
         mappedInput.wasReleased(MappedInputManager::Button::Confirm) || anyButtonPressed() || buttonContactClosed() ||
         mappedInput.isScreenTouchHeld(touchX, touchY) || mappedInput.wasScreenTouchReleased() ||
         gpio.wasTouchActivity() || pendingManualTurn != 0;
}

#if FREEINK_DEVICE_PICCO
void EpubReaderActivity::invalidateRasterCache() {
  rasterPendingPage.reset();
  rasterPreparedPage.reset();
  rasterPreparedPageNumber = -1;
  rasterPendingEntry = nullptr;
  rasterStage = RasterStage::None;
  rasterCache.clear();
  rasterBasePage = -1;
  rasterSpine = -1;
  rasterLayoutSignature = 0;
}

void EpubReaderActivity::synchronizeRasterSettings() {
  const uint32_t signature = readerRenderSpecSignature(readerTextRenderSpec(buildViewportWidth, buildViewportHeight));
  // The clipping layout signature does not include paragraph indentation.
  if (rasterSpine != currentSpineIndex || rasterLayoutSignature != signature ||
      rasterOrientation != SETTINGS.orientation || rasterParagraphIndent != textSettings().paragraphIndentSpaces ||
      rasterAntiAliasing != textSettings().textAntiAliasing || rasterInverted != SETTINGS.screenInverted) {
    invalidateRasterCache();
    rasterSpine = currentSpineIndex;
    rasterLayoutSignature = signature;
    rasterOrientation = SETTINGS.orientation;
    rasterParagraphIndent = textSettings().paragraphIndentSpaces;
    rasterAntiAliasing = textSettings().textAntiAliasing;
    rasterInverted = SETTINGS.screenInverted;
#if defined(SIMULATOR)
    LOG_DBG("ERS", "Page raster: invalidated for layout/display change");
#endif
  }
}

void EpubReaderActivity::idleRasterTick() {
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return;
  const auto internalHeap = HalMemory::getInternalHeap();
  if (rasterPreparedPage && (internalHeap.freeBytes < RASTER_PREPARED_FREE_RESERVE ||
                             internalHeap.largestBlockBytes < RASTER_PREPARED_BLOCK_RESERVE)) {
    rasterPreparedPage.reset();
    rasterPreparedPageNumber = -1;
  }
  if (!section || section->isBuilding() || CLIPPINGS.hasClippings() ||
      internalHeap.freeBytes < BACKGROUND_BUILD_MIN_FREE_HEAP ||
      internalHeap.largestBlockBytes < BACKGROUND_BUILD_MIN_MAX_ALLOC ||
      HalMemory::getPsramHeap().freeBytes < PageRasterCache::kPsramReserve) {
    if (rasterSpine >= 0) invalidateRasterCache();
    return;
  }
  // Page deserialization uses containers that cannot recover from every OOM.
  // Do not spend the reader's remaining internal heap on speculative work.
  if (internalHeap.freeBytes < RASTER_IDLE_MIN_FREE || internalHeap.largestBlockBytes < RASTER_PREPARED_BLOCK_RESERVE) {
    if (rasterPendingPage) {
      rasterPendingPage.reset();
      rasterPendingEntry = nullptr;
      rasterStage = RasterStage::None;
      rasterBasePage = -1;
    }
    return;
  }
  if (!renderer.hasFrameBuffer() || overlay != Overlay::None || !lastRenderCompleteMs ||
      millis() - lastRenderCompleteMs < 100 || hasPendingReaderInput())
    return;
  if (renderer.getBufferSize() != 48000 ||
      (textSettings().textAntiAliasing && !renderer.grayscaleCapabilities().supported()))
    return;

  synchronizeRasterSettings();
  const int current = section->currentPage;
  if (rasterBasePage != current) {
    // On an early turn, prioritize the new next page over finishing the old target.
    if (rasterPendingPage && rasterPendingEntry) {
#if defined(SIMULATOR)
      LOG_DBG("ERS", "Page raster: cancel page=%d after turn", rasterPendingEntry->page);
#endif
      rasterPendingPage.reset();
      rasterPendingEntry = nullptr;
      rasterStage = RasterStage::None;
    }
    if (rasterPreparedPage && rasterPreparedPageNumber != current + 1) {
      rasterPreparedPage.reset();
      rasterPreparedPageNumber = -1;
    }
    rasterBasePage = current;
    rasterAttemptedNext = false;
    rasterAttemptedCurrent = false;
  }
  if (!rasterPendingPage) {
    int target = -1;
    if (!rasterAttemptedNext) {
      rasterAttemptedNext = true;
      if (current + 1 < static_cast<int>(section->pageCount) && !rasterCache.find(current + 1)) target = current + 1;
    }
    if (target < 0 && !rasterAttemptedCurrent) {
      rasterAttemptedCurrent = true;
      if (!rasterCache.find(current)) target = current;
    }
    if (target < 0) return;
#if defined(SIMULATOR)
    const auto loadStarted = millis();
#endif
    auto page = section->loadPage(target);
    if (!page || page->hasImages()) return;
    const auto heapAfterLoad = HalMemory::getInternalHeap();
    if (heapAfterLoad.freeBytes < RASTER_PREPARED_FREE_RESERVE ||
        heapAfterLoad.largestBlockBytes < RASTER_PREPARED_BLOCK_RESERVE)
      return;
    constexpr size_t kPlaneBytes = 48000;
    auto* entry = rasterCache.prepare(target, kPlaneBytes * (textSettings().textAntiAliasing ? 3 : 1));
    if (!entry) return;
    rasterPendingPage = std::move(page);
    rasterPendingEntry = entry;
    rasterStage = RasterStage::Bw;
#if defined(SIMULATOR)
    LOG_DBG("ERS", "Page raster: begin page=%d current=%d load_alloc=%lums", target, current, millis() - loadStarted);
#endif
    // Let the main loop sample input between SD work and the first raster pass.
    return;
  }

#if defined(SIMULATOR)
  const auto started = millis();
#endif
  constexpr size_t kPlaneBytes = 48000;
  size_t plane = 0;
  GfxRenderer::RenderMode mode = GfxRenderer::BW;
  switch (rasterStage) {
    case RasterStage::None:
      return;
    case RasterStage::Bw:
      break;
    case RasterStage::GrayLsb:
      plane = 1;
      mode = GfxRenderer::GRAYSCALE_LSB;
      break;
    case RasterStage::GrayMsb:
      plane = 2;
      mode = GfxRenderer::GRAYSCALE_MSB;
      break;
  }
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  top += textSettings().screenMargin;
  left += textSettings().screenMargin;
  renderer.setRenderMode(mode);
  renderer.beginStripTarget(rasterPendingEntry->pixels.get() + plane * kPlaneBytes, 0, renderer.getDisplayHeight());
  renderer.clearScreen(mode == GfxRenderer::BW ? 0xFF : 0x00);
  auto scope = renderer.getFontCacheManager()->createPrewarmScope();
  rasterPendingPage->render(renderer, textSettings().getReaderFontId(), left, top);
  scope.endScanAndPrewarm();
  renderer.clearScreen(mode == GfxRenderer::BW ? 0xFF : 0x00);
  rasterPendingPage->render(renderer, textSettings().getReaderFontId(), left, top);
  renderer.endStripTarget();
  renderer.setRenderMode(GfxRenderer::BW);
#if defined(SIMULATOR)
  LOG_DBG("ERS", "Page raster: page=%d plane=%u idle=%lums", rasterPendingEntry->page, static_cast<unsigned>(plane),
          millis() - started);
#endif
  bool complete = false;
  switch (rasterStage) {
    case RasterStage::None:
      return;
    case RasterStage::Bw:
      if (textSettings().textAntiAliasing)
        rasterStage = RasterStage::GrayLsb;
      else
        complete = true;
      break;
    case RasterStage::GrayLsb:
      rasterStage = RasterStage::GrayMsb;
      break;
    case RasterStage::GrayMsb:
      complete = true;
      break;
  }
  if (complete) {
    if (rasterPendingPage->links.empty() && rasterPendingPage->footnotes.empty()
#if defined(SIMULATOR)
        && !std::getenv("CROSSPOINT_RASTER_VERIFY")
#endif
    ) {
      rasterPendingEntry->visibleTextOffset = rasterPendingPage->visibleTextOffset;
    }
    rasterPendingEntry->ready = true;
#if defined(SIMULATOR)
    LOG_DBG("ERS", "Page raster: ready page=%d", rasterPendingEntry->page);
#endif
    const auto heapAfterRender = HalMemory::getInternalHeap();
    if (!rasterPendingEntry->visibleTextOffset && rasterPendingEntry->page == current + 1 &&
        heapAfterRender.freeBytes >= RASTER_PREPARED_FREE_RESERVE &&
        heapAfterRender.largestBlockBytes >= RASTER_PREPARED_BLOCK_RESERVE) {
      rasterPreparedPageNumber = rasterPendingEntry->page;
      rasterPreparedPage = std::move(rasterPendingPage);
    } else {
      rasterPendingPage.reset();
    }
    rasterPendingEntry = nullptr;
    rasterStage = RasterStage::None;
  }
}
#endif

bool EpubReaderActivity::backgroundBuildTick() {
  RenderLock lock(RenderLock::Mode::Try);
  // Not under an open toolbar or panel: those repaint straight onto the page in the framebuffer.
  if (!lock.ownsLock() || overlay != Overlay::None || !backgroundBuildWanted()) return false;
  // A button is down or a page turn is queued: the next loop frames act on it first.
  if (buttonContactClosed() || anyButtonPressed() || pendingManualTurn != 0 || !buildTickHeapGate()) return false;
  // A build step can lend the framebuffer (image probes), which hands it back white while the
  // panel still shows the page; redraw so nothing is later painted over the blank buffer.
  const uint32_t loansBefore = renderer.frameBufferLoanCount();
  const ReaderIdleSlice slice;
#if FREEINK_DEVICE_EEGO_A4
  display.controllerIdle();
#endif
  const bool built = section->buildSomeMore(BACKGROUND_BUILD_PAGES_PER_TICK, &ReaderIdleSlice::shouldYield, &slice);
  if (renderer.frameBufferLoanCount() != loansBefore) {
    pageBufferStale = true;
    requestUpdate();
    return true;
  }
  if (!built) {
    LOG_ERR("ERS", "Background section build failed");
    backgroundBuildFailedSpine = currentSpineIndex;
    nextPageNumber = section->currentPage;
    section.reset();
    requestUpdate();
    return true;
  }
  // A finished layout can confirm the book's last page: redraw to show and save it.
  if (section->isBuildComplete() && (applyDeferredReposition() || (onLastPageOfBook() && !lastSavedAtEnd))) {
    requestUpdate();
    return true;
  }
  return false;
}

void EpubReaderActivity::idlePrewarmTick() {
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return;

  if (!section || section->isBuilding() || !renderer.hasFrameBuffer() || overlay != Overlay::None ||
      lastRenderCompleteMs == 0) {
    return;
  }
  if (idlePrewarmSpine != currentSpineIndex || idlePrewarmPage != section->currentPage) {
    // Look ahead in the direction the reader last moved; page 0 (e.g. a chapter jump) reads forward.
    idlePrewarmBackward =
        section->currentPage > 0 && (currentSpineIndex < idlePrewarmSpine ||
                                     (currentSpineIndex == idlePrewarmSpine && section->currentPage < idlePrewarmPage));
    idlePrewarmSpine = currentSpineIndex;
    idlePrewarmPage = section->currentPage;
    idlePrewarmOffset = 0;
  }
  auto* fcm = renderer.getFontCacheManager();
  if (!fcm) return;
  const int maxLookahead = fcm->getIdleLookaheadPages(textSettings().getReaderFontId());
  if (idlePrewarmOffset >= maxLookahead) return;

  // Single-page SD (.cpfont) reader fonts use a 400ms post-render debounce to protect
  // the SD card and avoid bus contention during rapid page turns (especially backward).
  // Multi-page TTF vector fonts on PSRAM prewarm immediately (0ms).
  const unsigned long debounceMs = (maxLookahead > 1) ? 0UL : 400UL;
  if (debounceMs > 0 && millis() - lastRenderCompleteMs <= debounceMs) {
    return;
  }

  if (ESP.getFreeHeap() <= RENDER_MIN_FREE_HEAP || ESP.getMaxAllocHeap() <= BACKGROUND_BUILD_MIN_MAX_ALLOC) {
    return;
  }

  float nx = 0.0f;
  float ny = 0.0f;
  if (buttonContactClosed() || anyButtonPressed() || pendingManualTurn != 0 ||
      (gpio.hasTouch() && gpio.isTouchHeldAt(nx, ny))) {
    return;
  }

  const int step = idlePrewarmOffset + 1;
  const int targetPage = idlePrewarmBackward ? section->currentPage - step : section->currentPage + step;
  if (targetPage < 0 || targetPage >= static_cast<int>(section->pageCount)) {
    idlePrewarmOffset = maxLookahead;
    return;
  }

  HalPowerManager::Lock powerLock;
  if (const auto p = section->loadPage(targetPage)) {
    const auto t0 = millis();
    auto scope = fcm->createPrewarmScope(true);
    p->render(renderer, SETTINGS.getReaderFontId(), 0, 0);
    if (!scope.endScanAndPrewarm()) {
      idlePrewarmOffset = maxLookahead;
      return;
    }
    LOG_DBG("ERS", "Idle prewarm: page %d in %lums", targetPage, millis() - t0);
    ++idlePrewarmOffset;
  } else {
    idlePrewarmOffset = maxLookahead;
  }
}

void EpubReaderActivity::openDictionaryWordSelect() {
  if (SETTINGS.dictionaryName[0] == '\0') {
    pendingLookupSelection = {};
    showDictionaryMessage = true;
    dictionaryMessageTime = millis();
    requestUpdate();
    return;
  }
  startClipSelection(-1, -1, ClipSelectionActivity::Mode::Lookup);
}

void EpubReaderActivity::startClipSelection(const int initialX, const int initialY,
                                            const ClipSelectionActivity::Mode mode) {
  const auto restoreSelection = pendingLookupSelection;
  pendingLookupSelection = {};
  if (!section || !epub || section->currentPage < 0 || section->currentPage >= section->pageCount) return;

  const int pageNumber = section->currentPage;
  const uint16_t pageCount = section->pageCount;
  const uint16_t spineIndex = static_cast<uint16_t>(currentSpineIndex);
  std::vector<std::unique_ptr<Page>> pages;
  pages.reserve(CLIP_SELECTION_PAGE_WINDOW);
  for (int pageOffset = 0; pageOffset < CLIP_SELECTION_PAGE_WINDOW && pageNumber + pageOffset < pageCount;
       ++pageOffset) {
    auto page = section->loadPage(pageNumber + pageOffset);
    if (!page) break;
    if (pageOffset == 0 && initialX >= 0 && CLIPPINGS.hasClippings()) {
      RenderLock lock;
      const int clippingIndex = clippingAtPoint(*page, initialX, initialY);
      if (clippingIndex >= 0) {
        const StrId options[] = {StrId::STR_CANCEL, StrId::STR_DELETE};
        loadFailurePopup.show(StrId::STR_DELETE_CLIPPING_CONFIRM, options, 2, 0, [this, clippingIndex](int choice) {
          if (choice != 1) return;
          RenderLock lock;
          const bool removed = CLIPPINGS.removeClippingAt(static_cast<size_t>(clippingIndex));
          if (!removed) LOG_ERR("CLIP", "Failed to delete highlighted clipping %d", clippingIndex);
          clippingMessage = removed ? StrId::STR_CLIPPING_REMOVED : StrId::STR_CLIPPING_DELETE_FAILED;
          showClippingMessage = true;
          clippingMessageTime = millis();
        });
        requestUpdate();
        return;
      }
    }
    pages.push_back(std::move(page));
  }
  if (pages.empty()) {
    LOG_ERR("CLIP", "Failed to load page %d for clipping selection", pageNumber);
    requestUpdate();
    return;
  }

  if (buildViewportWidth == 0 || buildViewportHeight == 0) {
    LOG_ERR("CLIP", "Cannot anchor clipping before the reader viewport is initialized");
    requestUpdate();
    return;
  }
  const uint32_t layoutSignature =
      readerRenderSpecSignature(readerTextRenderSpec(buildViewportWidth, buildViewportHeight));

  int marginTop, marginRight, marginBottom, marginLeft;
  renderer.getOrientedViewableTRBL(&marginTop, &marginRight, &marginBottom, &marginLeft);
  marginTop += textSettings().screenMargin;
  marginLeft += textSettings().screenMargin;

  std::string chapterTitle;
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex >= 0) chapterTitle = epub->getTocTitle(tocIndex);
  std::string bookTitle = epub->getTitle();
  std::string author = epub->getAuthor();

  auto activity =
      makeUniqueNoThrow<ClipSelectionActivity>(renderer, mappedInput, std::move(pages), marginLeft, marginTop,
                                               textSettings().getReaderFontId(), initialX, initialY, mode);
  if (activity && restoreSelection.valid) activity->setInitialSelection(restoreSelection);
  if (!activity) {
    LOG_ERR("CLIP", "Failed to allocate clipping selection activity");
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(activity), [this, spineIndex, pageNumber, pageCount, layoutSignature,
                                               bookTitle = std::move(bookTitle), author = std::move(author),
                                               chapterTitle = std::move(chapterTitle)](const ActivityResult& result) {
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    const auto& clipping = std::get<ClippingResult>(result.data);
    if (clipping.action == ClippingResult::Action::Find) {
      auto query = clipping.text;
      std::replace(query.begin(), query.end(), '\n', ' ');
      openSearchKeyboard(SearchMode::BookBeginning, std::move(query));
      return;
    }
    const uint16_t startPage = static_cast<uint16_t>(pageNumber + clipping.startPageOffset);
    const uint16_t endPage = static_cast<uint16_t>(pageNumber + clipping.endPageOffset);
    if (section && currentSpineIndex == spineIndex && endPage < section->pageCount) {
      section->currentPage = endPage;
      currentPageVisibleOffset = section->getVisibleTextOffsetForPage(endPage);
    }
    if (clipping.action == ClippingResult::Action::Bookmark) {
      addBookmark();
      showBookmarkMessage = true;
      bookmarkMessageTime = millis();
      requestUpdate();
      return;
    }
    if (clipping.action == ClippingResult::Action::Lookup) {
      auto page = section ? section->loadPage(section->currentPage) : nullptr;
      if (!page) {
        LOG_ERR("CLIP", "Failed to load lookup page");
        requestUpdate();
        return;
      }
      int top, right, bottom, left;
      renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
      std::string chapter = chapterTitle;
      if (section && currentSpineIndex == spineIndex) {
        // TOC anchors are indexed by rendered page, not by the selected word's offset.
        // Multiple chapter anchors on one page cannot be distinguished here.
        const int selectedTocIndex = section->getTocIndexForPage(startPage);
        if (selectedTocIndex >= 0) chapter = epub->getTocTitle(selectedTocIndex);
      }
      VocabularyContext vocabulary;
      vocabulary.title = std::move(bookTitle);
      vocabulary.author = std::move(author);
      vocabulary.chapter = std::move(chapter);
      vocabulary.page = startPage + 1;
      vocabulary.spine = spineIndex;
      vocabulary.startOffset = clipping.startOffset;
      if (SETTINGS.vocabularyHistoryEnabled && !vocabularyMetadata) {
        auto metadata = makeUniqueNoThrow<Epub::SyncMetadata>();
        if (metadata && epub->loadSyncMetadata(*metadata)) {
          vocabularyMetadata = std::move(metadata);
        }
      }
      if (vocabularyMetadata) {
        vocabulary.series = vocabularyMetadata->series;
        vocabulary.seriesIndex = vocabularyMetadata->seriesIndex;
      }
      auto lookup = makeUniqueNoThrow<DictionaryWordSelectActivity>(
          renderer, mappedInput, std::move(page), left + textSettings().screenMargin, top + textSettings().screenMargin,
          textSettings().getReaderFontId(), clipping.text, std::move(vocabulary));
      if (!lookup) {
        LOG_ERR("CLIP", "OOM: dictionary lookup activity");
        requestUpdate();
        return;
      }
      lookupReturnSelection = lookupReturnSelectionFor(clipping);
      startActivityForResult(std::move(lookup), [this](const ActivityResult& result) {
        if (!result.isCancelled && !mappedInput.hasTouch()) {
          pendingLookupSelection = lookupReturnSelection;
          openDictionaryWordSelect();
        }
      });
      return;
    }
    if (clipping.startOffset == UINT32_MAX || clipping.endOffset == UINT32_MAX ||
        clipping.endOffset <= clipping.startOffset) {
      clippingMessage = StrId::STR_CLIPPING_FAILED;
      showClippingMessage = true;
      clippingMessageTime = millis();
      requestUpdate();
      return;
    }
    const uint16_t paragraphIndex =
        section ? section->getParagraphIndexForPage(startPage).value_or(UINT16_MAX) : UINT16_MAX;
    const auto addResult = CLIPPINGS.addClipping(
        spineIndex, startPage, endPage, pageCount, clipping.startWordIndex, clipping.endWordIndex, clipping.wordCount,
        chapterTitle.c_str(), paragraphIndex, clipping.text, layoutSignature, clipping.startOffset, clipping.endOffset);
    bool exported = false;
    if (addResult == ClippingStore::AddResult::Added) {
      exported = ClippingsManager::saveClipping(bookTitle, author, chapterTitle, startPage + 1, clipping.text);
    }
    clippingMessage = addResult == ClippingStore::AddResult::LimitReached ? StrId::STR_CLIPPING_LIMIT_REACHED
                      : exported                                          ? StrId::STR_CLIPPING_SAVED
                      : addResult == ClippingStore::AddResult::Added      ? StrId::STR_CLIPPING_EXPORT_FAILED
                                                                          : StrId::STR_CLIPPING_FAILED;
    showClippingMessage = true;
    clippingMessageTime = millis();
    requestUpdate();
  });
}

void EpubReaderActivity::openFootnoteSelect(const bool reopenMenuOnCancel) {
  if (!section || currentPageFootnotes.empty()) return;
  if (currentPageFootnotes.size() == 1) {
    navigateToHref(currentPageFootnotes[0].href, true);
    return;
  }

  auto page = section->loadPage(section->currentPage);
  if (!page) return;

  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop += textSettings().screenMargin;
  orientedMarginLeft += textSettings().screenMargin;
  auto selector = makeUniqueNoThrow<EpubReaderFootnoteSelectActivity>(
      renderer, mappedInput, std::move(page), orientedMarginLeft, orientedMarginTop, textSettings().getReaderFontId());
  if (!selector) {
    LOG_ERR("ERA", "OOM: EpubReaderFootnoteSelectActivity");
    return;
  }
  startActivityForResult(std::move(selector), [this, reopenMenuOnCancel](const ActivityResult& result) {
    if (result.isCancelled) {
      if (reopenMenuOnCancel) {
        openReaderMenu();
      } else {
        requestUpdate();
      }
      return;
    }
    const auto& footnoteResult = std::get<FootnoteResult>(result.data);
    navigateToHref(footnoteResult.href, true);
    requestUpdate();
  });
}

void EpubReaderActivity::openClippings() {
  if (!CLIPPINGS.hasClippings()) {
    requestUpdate();
    return;
  }
  auto list = makeUniqueNoThrow<EpubReaderClippingListActivity>(renderer, mappedInput);
  if (!list) {
    LOG_ERR("CLIP", "OOM: clipping list");
    return;
  }
  startActivityForResult(std::move(list), [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      if (const auto* progress = std::get_if<ProgressChangeResult>(&result.data)) {
        applyProgressChange(*progress);
        return;
      }
    }
    requestUpdate();
  });
}

void EpubReaderActivity::loop() {
  if (loadFailurePopup.isActive()) {
    OptionPopup::DeferredSelection selection;
    bool redraw = false;
    {
      RenderLock lock;
      loadFailurePopup.handleInputDeferred(mappedInput, [&redraw] { redraw = true; }, selection);
    }
    selection.run();
    if (redraw) requestUpdate();
    if (cacheClearExitPending && !loadFailurePopup.isActive()) onGoHome();
    return;
  }
  if (bookmarkStorageNoticePending) {
    bookmarkStorageNoticePending = false;
    const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
    {
      RenderLock lock;
      loadFailurePopup.showMessage("", I18N.get(StrId::STR_BOOKMARK_STORAGE_UNAVAILABLE), options, 1, 0,
                                   [](int) {});
    }
    requestUpdate();
    return;
  }
  if (bookmarkRecoveredNoticePending) {
    bookmarkRecoveredNoticePending = false;
    const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
    {
      RenderLock lock;
      loadFailurePopup.showMessage("", I18N.get(StrId::STR_BOOKMARK_RECOVERED), options, 1, 0, [](int) {});
    }
    requestUpdate();
    return;
  }
  if (oversizedClippingNoticePending) {
    oversizedClippingNoticePending = false;
    const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
    {
      RenderLock lock;
      loadFailurePopup.showMessage("", I18N.get(StrId::STR_OVERSIZED_CLIPPINGS_READ_ONLY), options, 1, 0,
                                   [](int) {});
    }
    requestUpdate();
    return;
  }
  if (legacyClippingNoticePending) {
    legacyClippingNoticePending = false;
    const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
    {
      RenderLock lock;
      loadFailurePopup.showMessage("", I18N.get(StrId::STR_SAVED_HIGHLIGHTS_UNAVAILABLE), options, 1, 0,
                                   [](int) {});
    }
    requestUpdate();
    return;
  }
  // A screen transition may be delayed while Bluetooth releases its radio.
  // Once cache clear has unloaded metadata, do not treat it as a live book.
  if (cacheClearExitPending) return;
  if (!epub) {
    finish();
    return;
  }

  rememberBookOnceRendered();

  // The radio stopped for a chapter build: once the render task has let go of the lock, that page
  // is on screen; once the build tick below has finished the chapter, no parser is left alive and
  // the radio may start again.
  if (radioReleasedForBuild.load()) {
    RenderLock lock(RenderLock::Mode::Try);
    if (lock.ownsLock() && !(section && section->isBuilding())) {
      radioReleasedForBuild = false;
      bleturner::afterPaint();
    }
  }

  // The remote linked, or failed to, after the status bar showed its note: paint the page again.
  {
    RenderLock lock(RenderLock::Mode::Try);
    if (lock.ownsLock() && linkNoteTitle.repaint(bleturner::linkNote())) requestUpdate();
  }

  // A child may change orientation while this reader is stacked. Reflow
  // before rendering with a different frame size.
  if (appliedOrientation != SETTINGS.orientation) {
    applyOrientation(SETTINGS.orientation);
    requestUpdate();
    return;
  }


  const bool atEndOfBook = currentSpineIndex > 0 && currentSpineIndex >= epub->getSpineItemsCount();
  clearEndOfBookOptionsIfNeeded();

  if (SETTINGS.removeReadBooksFromRecents) {
    if (atEndOfBook && !recentsEntryRemoved) {
      recentsEntryRemoved = RECENT_BOOKS.removeByPath(epub->getPath());
    } else if (!atEndOfBook && recentsEntryRemoved) {
      RECENT_BOOKS.addBook(epub->getPath(), epub->getTitle(), epub->getAuthor(), epub->getThumbBmpPath());
      recentsEntryRemoved = false;
    }
  }

  if (atEndOfBook) {
    pendingReadFolderMove = SETTINGS.moveFinishedToReadFolder && !isInReadFolder(epub->getPath());
  } else {
    pendingReadFolderMove = false;
  }

  const auto touch =
      ReaderUtils::detectTouchPageTurn(renderer, mappedInput, ReaderUtils::isRtlBookLanguage(epub->getLanguage()));

  if (showBookmarkMessage && (millis() - bookmarkMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showBookmarkMessage = false;
    requestUpdate();
  }

  if (showDictionaryMessage && (millis() - dictionaryMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showDictionaryMessage = false;
    requestUpdate();
  }

  if (showFontDamagedMessage && (millis() - fontDamagedMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showFontDamagedMessage = false;
    requestUpdate();
  }

  // The toolbar reader menu owns all input while shown, ahead of the automatic page turn
  // below: the More panel's rate popup switches automatic turning on and leaves the panel
  // open, so the timer must neither flip the page under it nor eat the panel's next
  // Confirm/Back release.
  if (overlay != Overlay::None) {
    if (usesToolbarMenu()) {
      // Hold the interval at zero elapsed so closing the panel starts a fresh one.
      lastPageTurnTime = millis();
      handleOverlayInput();
      return;
    }
    // The style was switched off while an overlay was up (Settings reached via
    // the More panel); fall back to the clean page.
    {
      RenderLock lock;
      overlay = Overlay::None;
      discardOverlayPage();
    }
    requestUpdate();
    return;
  }
  int selectionX = 0;
  int selectionY = 0;
  if (!atEndOfBook && SETTINGS.touchReaderControls && mappedInput.wasScreenLongPress(selectionX, selectionY)) {
    automaticPageTurnActive = false;
    pendingManualTurn = 0;
    startClipSelection(selectionX, selectionY);
    return;
  }

  switch (mappedInput.homeButtonAction()) {
    case HomeButtonAction::FileBrowser:
    case HomeButtonAction::ReaderMenu:
    case HomeButtonAction::Bookmark:
    case HomeButtonAction::Sync:
    case HomeButtonAction::Dictionary:
    case HomeButtonAction::Footnotes:
    case HomeButtonAction::CreateClipping:
      automaticPageTurnActive = false;
      break;
    default:
      break;
  }

  if (automaticPageTurnActive) {
    const bool touchStopsAutoTurn = ReaderUtils::isTouchMenuGesture(renderer, mappedInput);
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) ||
        mappedInput.wasReleased(MappedInputManager::Button::Back) || touchStopsAutoTurn) {
      automaticPageTurnActive = false;
      if (!touchStopsAutoTurn) {
        requestUpdate();
        return;
      }
    }

    if (automaticPageTurnActive && !section) {
      requestUpdate();
      return;
    }

    if (automaticPageTurnActive && RenderLock::peek()) {
      lastPageTurnTime = millis();
      return;
    }

    if (automaticPageTurnActive && (millis() - lastPageTurnTime) >= pageTurnDuration) {
#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
      HalPerformanceTrace::input(true);
#endif
      const bool succeeded = pageTurn(true);
      notePageTurn(true, succeeded);
      requestUpdate();
      return;
    }
  }

  if (showClippingMessage && (millis() - clippingMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showClippingMessage = false;
    requestUpdate();
  }

  // While the end-of-book suggestion menu is up it owns Confirm/Back/navigation, so it
  // gets this tick's input first and the long-press shortcuts below stay inert behind it
  // -- a hold there must not drop a bookmark onto the suggestion screen or paint the
  // dictionary word picker over it. Anything the menu does not handle (long-press Back to
  // the file browser, say) still falls through to the regular handlers.
  if (handleEndOfBookMenu()) {
    return;
  }
  const bool endOfBookMenuOpen = endOfBookMenuActive();

  const unsigned long confirmHoldMs = confirmLongPressThreshold();
  // wasLongPressed() suppresses the release that follows it, so leave it unpolled while
  // the end-of-book menu owns Confirm -- otherwise the menu never sees that release.
  const bool confirmLongPressed = !endOfBookMenuOpen && confirmHoldMs != 0 &&
                                  mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, confirmHoldMs);
  const bool confirmReleased = mappedInput.wasReleased(MappedInputManager::Button::Confirm);
  if (confirmLongPressed) {
    switch (SETTINGS.longPressMenuFunction) {
      case CrossPointSettings::LP_MENU_BOOKMARK:
        addBookmark();
        showBookmarkMessage = true;
        bookmarkMessageTime = millis();
        requestUpdate();
        break;
      case CrossPointSettings::LP_MENU_KOSYNC:
        if (launchKOReaderSync()) {
          return;
        }
        break;
      case CrossPointSettings::LP_MENU_DICTIONARY:
        openDictionaryWordSelect();
        return;
      case CrossPointSettings::LP_MENU_CREATE_CLIPPING:
        startClipSelection();
        return;
      case CrossPointSettings::LP_MENU_FOOTNOTES:
        if (footnoteDepth > 0) {
          restoreSavedPosition();
        } else {
          openFootnoteSelect(false);
        }
        return;
      case CrossPointSettings::LP_MENU_READER_MENU:
      case CrossPointSettings::LP_MENU_DISABLED:
      default:
        break;
    }
  }

  if (!endOfBookMenuOpen) {
    switch (mappedInput.homeButtonAction()) {
      case HomeButtonAction::Bookmark:
        if (!showBookmarkMessage) {
          addBookmark();
          showBookmarkMessage = true;
          bookmarkMessageTime = millis();
          requestUpdate();
        }
        return;
      case HomeButtonAction::Sync:
        launchKOReaderSync();
        return;
      case HomeButtonAction::Dictionary:
        if (!showDictionaryMessage) openDictionaryWordSelect();
        return;
      case HomeButtonAction::CreateClipping:
        startClipSelection();
        return;
      case HomeButtonAction::ReaderMenu:
        if (usesToolbarMenu() && section)
          openOverlay(Overlay::Toolbar);
        else
          openReaderMenu();
        return;
      default:
        break;
    }
  }

  // Link taps take priority over the reader-menu and page-turn zones.
  if (!atEndOfBook && !currentPageLinks.empty() && SETTINGS.touchReaderControls && mappedInput.hasTouch()) {
    int touchX = 0;
    int touchY = 0;
    if (mappedInput.wasScreenTapped(touchX, touchY)) {
      const auto* link = EpubReaderUtils::linkAtPoint(currentPageLinks, touchX, touchY, currentPageLinkMarginLeft,
                                                      currentPageLinkMarginTop);
      if (link) {
        navigateToHref(link->href, true);
        haptic_feedback::touchAction();
        return;
      }
    }
  }

  const bool touchMenu = ReaderUtils::isTouchMenuGesture(renderer, mappedInput);
  if (confirmReleased || touchMenu) {
    if (touchMenu) haptic_feedback::touchAction();
    // Toolbar style: the page is on screen and in the framebuffer, so paint the
    // toolbar over it (one refresh) instead of pushing a full-screen menu.
    if (usesToolbarMenu() && section) {
      pendingManualTurn = 0;
      openOverlay(Overlay::Toolbar);
    } else {
      openReaderMenu();
    }
    return;  // no build step before the menu shows
  }

  if (footnoteDepth > 0 && mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() < ReaderUtils::GO_BACK_OR_HOME_MS) {
    restoreSavedPosition();
    return;
  }

  if (handleBackNavigation()) {
    return;
  }

  if (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::CREATE_CLIPPING && mappedInput.wasPowerSingleClick() &&
      !mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    startClipSelection();
    return;
  }

  if ((!endOfBookMenuOpen && mappedInput.homeButtonAction() == HomeButtonAction::Footnotes) ||
      (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::FOOTNOTES && mappedInput.wasPowerSingleClick() &&
       !mappedInput.wasReleased(MappedInputManager::Button::Down))) {
    if (footnoteDepth > 0) {
      restoreSavedPosition();
    } else {
      openFootnoteSelect(false);
    }
    return;
  }

  constexpr unsigned long kMinManualTurnGapMs = 200;
  bool turnGuardActive = RenderLock::peek() || (millis() - lastPageTurnTime) < kMinManualTurnGapMs;
  bool queuedTurnTouch = false;
  // Taps queued while the panel was busy collapse into one refresh that
  // lands on the final page. A run pauses at a chapter edge: the next
  // section has to load before it can be paged through.
  const auto applyQueuedTurns = [this, &queuedTurnTouch](const int8_t pending) -> int8_t {
    const bool forward = pending > 0;
    int queued = forward ? pending : -pending;
    int held = 0;
    if (forward) {
      const auto turns =
          splitQueuedForwardTurns(queued, section->isBuilding(), section->currentPage, section->pageCount);
      queued = turns.now;
      held = turns.held;
    }
    bool succeeded = false;
    while (queued > 0 && section && !isAtEndOfBook()) {
      if (!pageTurnLocked(forward)) break;
      succeeded = true;
      --queued;
    }
    readerSession.noteTurn(forward, succeeded);
    queuedTurnTouch = succeeded && pendingManualTurnTouch;
    pendingManualTurnTouch = false;
    requestUpdate();
    // Held turns follow the render that finds where the chapter ends; a run
    // that crossed into another chapter resumes once that chapter has loaded.
    const int carried = isAtEndOfBook() ? 0 : queuedTurnsToCarry(queued, held, !section);
    return static_cast<int8_t>(forward ? carried : -carried);
  };
  if (pendingManualTurn != 0 && !turnGuardActive) {
    RenderLock lock(RenderLock::Mode::Try);
    turnGuardActive = !lock.ownsLock();
    if (!turnGuardActive && drainQueuedTurns(pendingManualTurn, section != nullptr, millis() - lastPageTurnTime,
                                             applyQueuedTurns) == QueuedTurnsPass::Done) {
      lock.unlock();
      if (queuedTurnTouch) haptic_feedback::touchAction();
      return;
    }
  }

  auto [prevTriggered, nextTriggered, fromTilt] = ReaderUtils::detectPageTurn(mappedInput);
  prevTriggered = prevTriggered || touch.prev;
  nextTriggered = nextTriggered || touch.next;
  if (!prevTriggered && !nextTriggered) {
    // Input has priority over both the build and idle rendering.
    {
      RenderLock lock(RenderLock::Mode::Try);
      // At the watermark, renderBook starts the required build after releasing the radio.
      if (lock.ownsLock() && overlay == Overlay::None && section && !section->isBuilding() && section->isPartial() &&
          buildViewportWidth > 0 && !partialRebuildStartFailed && !bleturner::holdsHeap() &&
          section->currentPage + PARTIAL_REBUILD_START_MARGIN >= static_cast<int>(section->pageCount) &&
          !hasPendingReaderInput()) {
        const ReaderRenderSpec buildSpec = readerTextRenderSpec(buildViewportWidth, buildViewportHeight);
#if FREEINK_DEVICE_PICCO
        invalidateRasterCache();
#endif
        if (!section->startBuild(buildSpec)) {
          partialRebuildStartFailed = true;
          LOG_ERR("ERS", "Failed to start deferred partial extension build");
        } else {
          LOG_DBG("ERS", "Reader near partial watermark (%d/%d), resuming extension build", section->currentPage,
                  section->pageCount);
        }
      }
    }
    if (!backgroundBuildTick()) {
#if FREEINK_DEVICE_PICCO
      idleRasterTick();
#else
      idlePrewarmTick();
#endif
    }
    return;
  }

  if (handleEndOfBookPageTurn(prevTriggered, nextTriggered)) {
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Power) &&
      mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    return;
  }

  const unsigned long heldMs = (touch.prev || touch.next) ? touch.heldMs : mappedInput.getHeldTime();
  const bool longPress = !fromTilt && heldMs >= ReaderUtils::SKIP_HOLD_MS;
  if (longPress && SETTINGS.longPressButtonBehavior == SETTINGS.CHAPTER_SKIP) {
#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
    HalPerformanceTrace::input(nextTriggered);
#endif
    const bool succeeded = skipPages(nextTriggered ? 1 : -1);
    notePageTurn(false, succeeded);
    if (succeeded && (touch.prev || touch.next)) haptic_feedback::touchAction(true);
    requestUpdate();
    return;
  }

  if (longPress && SETTINGS.longPressButtonBehavior == SETTINGS.ORIENTATION_CHANGE) {
    const uint8_t newOrientation =
        nextTriggered ? (SETTINGS.orientation - 1 + SETTINGS.ORIENTATION_COUNT) % SETTINGS.ORIENTATION_COUNT
                      : (SETTINGS.orientation + 1) % SETTINGS.ORIENTATION_COUNT;
    applyOrientation(newOrientation);
    if (touch.prev || touch.next) haptic_feedback::touchAction(true);
    requestUpdate();
    return;
  }

  const bool sectionLoaded = section != nullptr;
  // While a chapter loads, presses can adjust turns carried over from the previous chapter.
  if (sectionLoaded ? turnGuardActive : pendingManualTurn != 0) {
    pendingManualTurn = queueTurn(pendingManualTurn, !prevTriggered);
    pendingManualTurnTouch = touch.prev || touch.next;
    return;
  }
  if (!sectionLoaded) {
    requestUpdate();
    return;
  }

  const bool succeeded = pageTurn(!prevTriggered);
  notePageTurn(!prevTriggered, succeeded);
  if (succeeded && (touch.prev || touch.next)) haptic_feedback::touchAction();
  requestUpdate();
}

void EpubReaderActivity::jumpToPercent(int percent) {
  if (!epub) return;
  const size_t bookSize = epub->getBookSize();
  if (bookSize == 0) return;

  percent = clampPercent(percent);

  size_t targetSize =
      (bookSize / 100) * static_cast<size_t>(percent) + (bookSize % 100) * static_cast<size_t>(percent) / 100;
  if (percent >= 100) targetSize = bookSize - 1;

  const int spineCount = epub->getSpineItemsCount();
  if (spineCount == 0) return;

  int targetSpineIndex = spineCount - 1;
  size_t prevCumulative = 0;

  const int found = epub->getSpineIndexForSize(targetSize);
  if (found >= 0) {
    targetSpineIndex = found;
    prevCumulative = (found > 0) ? epub->getCumulativeSpineItemSize(found - 1) : 0;
  }

  const size_t cumulative = epub->getCumulativeSpineItemSize(targetSpineIndex);
  const size_t spineSize = (cumulative > prevCumulative) ? (cumulative - prevCumulative) : 0;
  const float progress =
      (spineSize == 0) ? 0.0f : static_cast<float>(targetSize - prevCumulative) / static_cast<float>(spineSize);

  {
    RenderLock lock;
    discardOverlayPage();
    clearDeferredReposition();
    pendingSpineProgress = std::clamp(progress, 0.0f, 1.0f);
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = 0;
    pendingPercentJump = true;
    section.reset();
  }
  requestUpdate();
}

void EpubReaderActivity::applyProgressChange(const ProgressChangeResult& sync, const bool saveOrigin) {
  if (sync.hasImagePosition) {
    uint32_t crc = 0, size = 0;
    TaskWatchdogYield watchdog;
    if (sync.spineIndex < 0 || sync.spineIndex >= epub->getSpineItemsCount() ||
        !epub->getItemContentIdentity(epub->getSpineItem(sync.spineIndex).href, crc, size,
                                      [](void* context) { static_cast<TaskWatchdogYield*>(context)->tick(); },
                                      &watchdog) || crc != sync.imageChapterCrc || size != sync.imageChapterSize) {
      const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
      {
        RenderLock lock;
        loadFailurePopup.showMessage("", I18N.get(StrId::STR_IMAGE_PROGRESS_UNAVAILABLE), options, 1, 0, [](int) {});
      }
      requestUpdate();
      return;
    }
    {
      RenderLock lock;
      if (saveOrigin) rememberLinkPosition();
      clearDeferredReposition();
      currentSpineIndex = cachedSpineIndex = sync.spineIndex;
      nextPageNumber = std::max(0, sync.page);
      if (sync.hasVisibleTextOffset) cachedVisibleTextOffset = sync.visibleTextOffset;
      cachedImagePosition = ProgressFile::ImagePosition{sync.imageSourceOffset, sync.imageOccurrence, crc, size};
      imageIdentitySpineIndex = sync.spineIndex;
      imageIdentityCrc = crc;
      imageIdentitySize = size;
      section.reset();
    }
    requestUpdate();
    return;
  }
  if (sync.hasVisibleTextOffset && sync.spineIndex >= 0 && sync.spineIndex < epub->getSpineItemsCount()) {
    RenderLock lock;
    if (saveOrigin) rememberLinkPosition();
    clearDeferredReposition();
    const auto page = section && currentSpineIndex == sync.spineIndex
                          ? section->getPageForVisibleTextOffset(sync.visibleTextOffset)
                          : std::nullopt;
    if (page) {
      section->currentPage = *page;
    } else {
      currentSpineIndex = sync.spineIndex;
      pendingOffsetJump = sync.visibleTextOffset;
      nextPageNumber = std::max(0, sync.page);
      section.reset();
    }
    requestUpdate();
    return;
  }

  int targetSpineIndex = sync.spineIndex;
  int targetPage = sync.page;
  const int activeTotalPages = section ? section->estimatedTotalPages() : 0;
  const bool cachedPageMatchesActiveSection = section && sync.totalPages > 0 && currentSpineIndex == sync.spineIndex &&
                                              sync.page >= 0 && sync.page < sync.totalPages &&
                                              activeTotalPages == sync.totalPages;

  if (!cachedPageMatchesActiveSection && sync.hasSavedProgress) {
    const int totalPages = section ? section->estimatedTotalPages() : cachedChapterTotalPageCount;
    CrossPointPosition fallback =
        ProgressMapper::toCrossPoint(epub, {sync.xpath, sync.percentage}, renderer, currentSpineIndex, totalPages);
    targetSpineIndex = fallback.spineIndex;
    targetPage = fallback.pageNumber;
  }

  RenderLock lock;
  if (saveOrigin) rememberLinkPosition();
  clearDeferredReposition();

  if (currentSpineIndex != targetSpineIndex) {
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = targetPage;
    section.reset();
  } else if (section && section->currentPage != targetPage) {
    const int clampedTargetPage = std::max(0, targetPage);
    section->currentPage = clampedTargetPage;
  } else if (!section) {
    nextPageNumber = targetPage;
  }
  requestUpdate();
}

void EpubReaderActivity::jumpToAdjacentBookmark(const bool forward) {
  const BookmarkEntry* target = nullptr;
  {
    RenderLock lock;
    if (!epub || !currentPageVisibleOffset || pageReadFailed) return;
    const auto spineCount = epub->getSpineItemsCount();
    const auto offset = *currentPageVisibleOffset;
    const auto currentImage = currentImageSpineIndex == currentSpineIndex ? currentPageImagePosition : std::nullopt;
    // Image-only pages can share the next text page's offset. Order tied
    // images by their source position and put the text anchor after them.
    const auto currentKey =
        std::tuple{currentSpineIndex, offset, !currentImage, currentImage ? currentImage->sourceOffset : 0u,
                   currentImage ? currentImage->occurrence : 0u};
    auto bestKey = currentKey;
    const int followingPage = chapterPosition().pageIndex + 1;
    const bool hasFollowingPage = section && followingPage < section->pageCount;
    const bool lastPage = section && !hasFollowingPage && !section->isBuilding() && !section->isPartial();
    const auto followingOffset = hasFollowingPage ? section->getVisibleTextOffsetForPage(followingPage) : std::nullopt;
    for (const auto& bookmark : cachedBookmarks) {
      if (!bookmark.hasVisibleTextOffset || !canOpenBookmark(bookmark, spineCount)) continue;
      // Reflow can put several text bookmarks on the current page. Skip each
      // using its text offset and the two page boundaries.
      if (bookmark.computedSpineIndex == currentSpineIndex && !bookmark.hasImagePosition &&
          bookmark.visibleTextOffset >= offset &&
          (lastPage || (followingOffset && bookmark.visibleTextOffset < *followingOffset))) {
        continue;
      }
      const auto key = bookmarkOrderKey(bookmark);
      const bool adjacent =
          forward ? key > currentKey && (!target || key < bestKey) : key < currentKey && (!target || key > bestKey);
      if (!adjacent) continue;
      target = &bookmark;
      bestKey = key;
    }
    if (!target) {
      const char* options[] = {tr(STR_OK_BUTTON)};
      loadFailurePopup.showMessage("", forward ? tr(STR_NO_NEXT_BOOKMARK) : tr(STR_NO_PREVIOUS_BOOKMARK), options, 1, 0,
                                   [](int) {});
    }
  }
  if (target) {
    applyProgressChange(bookmarkDestination(*target), true);
  } else {
    requestUpdate();
  }
}

int EpubReaderActivity::currentTocIndex(bool* fallbackAnchorAhead) const {
  if (fallbackAnchorAhead) *fallbackAnchorAhead = false;
  if (!epub) return -1;
  if (section) return section->getTocIndexForPage(section->currentPage, fallbackAnchorAhead);
  // Child screens may have released the section; its saved anchor map remains readable.
  Section cachedSection(epub, currentSpineIndex, renderer);
  return cachedSection.getTocIndexForPage(nextPageNumber);
}

void EpubReaderActivity::releaseSectionForChild() {
  if (!section) return;
  rememberCurrentContentOffset();
  cachedSpineIndex = currentSpineIndex;
  cachedChapterTotalPageCount = section->pageCount;
  nextPageNumber = section->currentPage;
  section.reset();
}

void EpubReaderActivity::openChapterSelection(std::optional<std::string> filter) {
  int tocIndex = 0;
  {
    RenderLock lock;
    if (!filter) tocIndex = std::max(0, currentTocIndex());
    // Let the list prewarm its visible glyphs without retaining a second
    // chapter's pagination buffers underneath it.
    releaseSectionForChild();
  }
  auto chapters =
      makeUniqueNoThrow<EpubReaderChapterSelectionActivity>(renderer, mappedInput, epub, tocIndex, std::move(filter));
  if (!chapters) {
    LOG_ERR("ERS", "OOM: chapter selection");
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(chapters), [this](const ActivityResult& result) {
    if (result.isCancelled) {
      openReaderMenu();
      return;
    }
    const auto& chapter = std::get<ChapterResult>(result.data);
    RenderLock lock;
    clearDeferredReposition();
    currentSpineIndex = chapter.spineIndex;
    pendingAnchor = chapter.anchor;
    nextPageNumber = 0;
    requestUpdate();
  });
}

void EpubReaderActivity::openSearchKeyboard(const SearchMode mode, std::string selection) {
  {
    RenderLock lock;
    releaseSectionForChild();
  }
  const bool chapters = mode == SearchMode::ChapterTitles;
  const auto title = chapters                          ? StrId::STR_READER_FIND_CHAPTER
                     : mode == SearchMode::CurrentPage ? StrId::STR_READER_FIND_FROM_HERE
                                                       : StrId::STR_READER_FIND_IN_BOOK;
  const bool fromSelection = !selection.empty();
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, I18N.get(title),
                                                           fromSelection ? std::move(selection)
                                                           : chapters    ? ""
                                                                         : bookSearchQuery,
                                                           EpubReaderSearchActivity::QUERY_BYTES);
  if (!keyboard) {
    LOG_ERR("ERS", "OOM: search keyboard");
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(keyboard), [this, mode, chapters, fromSelection](const ActivityResult& result) {
    if (result.isCancelled) {
      if (!fromSelection) openReaderMenu();
      return;
    }
    const auto& query = std::get<KeyboardResult>(result.data).text;
    if (chapters) {
      openChapterSelection(query);
    } else {
      startBookSearch(query, mode);
    }
  });
}

void EpubReaderActivity::openPageSelection() {
  uint32_t pageCount;
  int originPage;
  int spine;
  {
    RenderLock lock;
    pageCount = section ? section->pageCount : 0;
    if (pageCount == 0) {
      const char* options[] = {tr(STR_OK_BUTTON)};
      loadFailurePopup.showMessage("", tr(STR_READER_PAGE_RANGE_UNAVAILABLE), options, 1, 0, [](int) {});
      requestUpdate();
      return;
    }
    spine = currentSpineIndex;
    originPage = section->currentPage;
  }
  auto keyboard =
      makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_GO_TO_CHAPTER_PAGE), pageCount);
  if (!keyboard) {
    LOG_ERR("ERS", "OOM: chapter page input");
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(keyboard), [this, spine, originPage](const ActivityResult& result) {
    if (result.isCancelled) return;
    const int page = static_cast<int>(std::get<NumberResult>(result.data).value - 1);
    if (page == originPage) return;
    ProgressChangeResult destination;
    destination.spineIndex = spine;
    destination.page = page;
    applyProgressChange(destination, true);
  });
}

void EpubReaderActivity::startBookSearch(const std::string& query, const SearchMode mode) {
  ReaderRenderSpec spec;
  int scanSpine = 0;
  int scanPage = 0;
  {
    RenderLock lock;
    if (buildViewportWidth == 0 || buildViewportHeight == 0) return;
    spec = readerTextRenderSpec(buildViewportWidth, buildViewportHeight);
    releaseSectionForChild();
    if (mode != SearchMode::BookBeginning) {
      scanSpine = currentSpineIndex;
      scanPage = nextPageNumber + (mode == SearchMode::NextPage ? 1 : 0);
    }
  }
  auto search = makeUniqueNoThrow<EpubReaderSearchActivity>(renderer, mappedInput, epub, spec, query, scanSpine,
                                                            scanPage, mode == SearchMode::PreviousPage);
  if (!search) {
    LOG_ERR("ERS", "OOM: book search");
    requestUpdate();
    return;
  }
  if (mode == SearchMode::BookBeginning || mode == SearchMode::CurrentPage) bookSearchQuery = query;
  startActivityForResult(std::move(search), [this](const ActivityResult& result) {
    if (result.isCancelled) return;
    const auto& location = std::get<ProgressChangeResult>(result.data);
    {
      RenderLock lock;
      const int page = section ? section->currentPage : nextPageNumber;
      if (location.spineIndex == currentSpineIndex && location.page == page) return;
      rememberLinkPosition();
      clearDeferredReposition();
      currentSpineIndex = location.spineIndex;
      nextPageNumber = location.page;
      section.reset();
    }
    requestUpdate();
  });
}

void EpubReaderActivity::onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action) {
  auto progressChangeResultHandler = [this](const ActivityResult& result) {
    loadCachedBookmarks();
    if (result.isCancelled) {
      openReaderMenu();
    } else {
      const auto& sync = std::get<ProgressChangeResult>(result.data);

      applyProgressChange(sync);
    }
  };

  switch (action) {
    case EpubReaderMenuActivity::MenuAction::SELECT_CHAPTER:
      openChapterSelection();
      break;
    case EpubReaderMenuActivity::MenuAction::FIND_CHAPTER:
      openSearchKeyboard(SearchMode::ChapterTitles);
      break;
    case EpubReaderMenuActivity::MenuAction::FIND_IN_BOOK:
      openSearchKeyboard(SearchMode::BookBeginning);
      break;
    case EpubReaderMenuActivity::MenuAction::FIND_FROM_HERE:
      openSearchKeyboard(SearchMode::CurrentPage);
      break;
    case EpubReaderMenuActivity::MenuAction::FIND_NEXT_PAGE:
      startBookSearch(bookSearchQuery, SearchMode::NextPage);
      break;
    case EpubReaderMenuActivity::MenuAction::FIND_PREVIOUS_PAGE:
      startBookSearch(bookSearchQuery, SearchMode::PreviousPage);
      break;
    case EpubReaderMenuActivity::MenuAction::FOOTNOTES: {
      openFootnoteSelect(true);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TEXT_SETTINGS: {
      startActivityForResult(std::make_unique<TextSettingsActivity>(renderer, mappedInput, &sdFontSystem.registry(),
                                                                    TextSettingsActivity::Tab::Family),
                             [this](const ActivityResult&) {
                               {
                                 RenderLock lock;
                                 releaseSectionForChild();
                                 if (bookText.enabled) sdFontSystem.ensureLoaded(renderer, bookText.values);
                               }
                               openReaderMenu();
                             });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::BLUETOOTH:
    case EpubReaderMenuActivity::MenuAction::NIGHT_MODE:
      // Handled in-place by EpubReaderMenuActivity so its On/Off value updates
      // without closing the menu.
      break;
    case EpubReaderMenuActivity::MenuAction::AUTO_PAGE_TURN:
    case EpubReaderMenuActivity::MenuAction::ROTATE_SCREEN:
      // The list menu returns these values separately. The toolbar handles them in place.
      break;
    case EpubReaderMenuActivity::MenuAction::FRONTLIGHT:
      // Handled in-place by EpubReaderMenuActivity using the live frontlight HAL.
      break;
    case EpubReaderMenuActivity::MenuAction::GO_TO_PERCENT: {
      const int initialPercent = bookPercentFor(chapterPosition());
      startActivityForResult(
          std::make_unique<EpubReaderPercentSelectionActivity>(renderer, mappedInput, initialPercent),
          [this](const ActivityResult& result) {
            if (result.isCancelled) {
              openReaderMenu();
            } else {
              jumpToPercent(std::get<PercentResult>(result.data).percent);
            }
          });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::GO_TO_CHAPTER_PAGE:
      openPageSelection();
      break;
    case EpubReaderMenuActivity::MenuAction::DICTIONARY: {
      openDictionaryWordSelect();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DISPLAY_QR: {
      if (section && section->currentPage >= 0 && section->currentPage < section->pageCount) {
        std::string fullText = section->getTextFromSectionFile();
        if (!fullText.empty()) {
          startActivityForResult(std::make_unique<QrDisplayActivity>(renderer, mappedInput, fullText),
                                 [this](const ActivityResult&) { openReaderMenu(); });
          break;
        }
      }
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::GO_HOME: {
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::DELETE_CACHE: {
      bool clearFailed = false;
      {
        RenderLock lock;
        if (epub) {
          const std::string cacheRoot = epub->getCachePath();
          bool saved = false;
          // The metadata lookup takes its own lock before accessing storage.
          // Snapshot before taking the storage lock to keep that order.
          auto exitInfo = makeUniqueNoThrow<ScreenshotInfo>(getScreenshotInfo());
          if (!exitInfo) {
            cacheClearExitPending = true;
            clearFailed = true;
          } else {
            {
              HalStorage::ExclusiveStorage storageLock;
              const int page = section ? section->currentPage : nextPageNumber;
              uint8_t data[ProgressFile::EPUB_IMAGE_PROGRESS_SIZE];
              size_t size = 0;
              if (!pageReadFailed && !currentPageUnanchoredImage && page >= 0 && currentPageVisibleOffset.has_value() &&
                  currentSpineIndex == lastSavedSpineIndex && page == lastSavedPage &&
                  currentPageVisibleOffset == lastSavedVisibleTextOffset &&
                  ProgressFile::read(cacheRoot, data, size) == ProgressFile::ReadResult::Loaded &&
                  (size == 10 || size == ProgressFile::EPUB_TEXT_PROGRESS_SIZE || size == sizeof(data))) {
                const auto u16 = [&data](size_t i) { return data[i] | (data[i + 1] << 8); };
                const uint32_t offset = static_cast<uint32_t>(data[6]) | (static_cast<uint32_t>(data[7]) << 8) |
                                        (static_cast<uint32_t>(data[8]) << 16) | (static_cast<uint32_t>(data[9]) << 24);
                saved = u16(0) == lastSavedSpineIndex && u16(2) == lastSavedPage && u16(4) == lastSavedPageCount &&
                        offset == *lastSavedVisibleTextOffset;
                if (saved && lastSavedImagePosition) {
                  const auto u32 = [&data](size_t i) {
                    return static_cast<uint32_t>(data[i]) | (static_cast<uint32_t>(data[i + 1]) << 8) |
                           (static_cast<uint32_t>(data[i + 2]) << 16) | (static_cast<uint32_t>(data[i + 3]) << 24);
                  };
                  saved = size == sizeof(data) && u32(11) == lastSavedImagePosition->sourceOffset &&
                          u32(15) == lastSavedImagePosition->occurrence &&
                          u32(19) == lastSavedImagePosition->chapterCrc &&
                          u32(23) == lastSavedImagePosition->chapterSize;
                } else if (saved) {
                  saved = size == 10 || size == ProgressFile::EPUB_TEXT_PROGRESS_SIZE;
                }
              }
              if (saved) {
                cacheClearExitPending = true;
                cacheClearExitInfo = std::move(exitInfo);
                if (section) {
                  nextPageNumber = section->currentPage;
                  cachedChapterTotalPageCount = section->estimatedTotalPages();
                }
                section.reset();
                ImageBlock::setExtractor(nullptr, nullptr);
                clearFailed = !epub->closeMetadataFile() || !clearBookDerivedCache(cacheRoot);
              }
            }
            if (!saved) {
              LOG_ERR("ERS", "Cannot clear cache: saved progress could not be preserved");
              pendingSyncSaveError = true;
              requestUpdate();
              return;
            }
          }
        }
      }
      if (clearFailed) {
        LOG_ERR("ERS", "Failed to clear generated book cache");
        const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
        {
          RenderLock lock;
          loadFailurePopup.showMessage("", I18N.get(StrId::STR_CLEAR_CACHE_FAILED), options, 1, 0, [](int) {});
        }
        requestUpdate();
        return;
      }
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::SCREENSHOT: {
      {
        RenderLock lock;
        pendingScreenshot = true;
      }
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SYNC: {
      launchKOReaderSync();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::BOOKMARKS: {
      startActivityForResult(
          std::make_unique<EpubReaderBookmarksActivity>(renderer, mappedInput, epub, epub->getPath()),
          progressChangeResultHandler);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::PREVIOUS_BOOKMARK:
      jumpToAdjacentBookmark(false);
      break;
    case EpubReaderMenuActivity::MenuAction::NEXT_BOOKMARK:
      jumpToAdjacentBookmark(true);
      break;
    case EpubReaderMenuActivity::MenuAction::SAVE_CLIPPING: {
      startClipSelection();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::VIEW_CLIPPINGS: {
      openClippings();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TOGGLE_BOOKMARK: {
      addBookmark();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::RETURN_TO_POSITION: {
      restoreSavedPosition();
      break;
    }
  }
}

unsigned long EpubReaderActivity::confirmLongPressThreshold() const {
  // The setting is hidden on these boards, so a stale stored value must not act.
  if (BoardConfig::hasTouch()) return 0;
  switch (SETTINGS.longPressMenuFunction) {
    case CrossPointSettings::LP_MENU_BOOKMARK:
    case CrossPointSettings::LP_MENU_DICTIONARY:
    case CrossPointSettings::LP_MENU_CREATE_CLIPPING:
    case CrossPointSettings::LP_MENU_FOOTNOTES:
      return ReaderUtils::BOOKMARK_HOLD_MS;
    case CrossPointSettings::LP_MENU_KOSYNC:
      return KOREADER_STORE.hasCredentials() ? ReaderUtils::GO_HOME_MS : 0;
    case CrossPointSettings::LP_MENU_READER_MENU:
    case CrossPointSettings::LP_MENU_DISABLED:
    default:
      return 0;
  }
}

bool EpubReaderActivity::launchKOReaderSync() {
  flushReaderSession();

  // Without a KOReader server the sync activity only brings the device online
  // and drains that outbox; a failed join exits back to the reader with the
  // events still queued.
  if (!KOREADER_STORE.hasCredentials()) {
    activityManager.replaceActivity(std::make_unique<KOReaderSyncActivity>(
        renderer, mappedInput, epub->getPath(), getCurrentPosition(), SavedProgressPosition{}, "",
        /*pluginEventsOnly=*/true));
    return true;
  }

  RenderLock renderLock;

  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->estimatedTotalPages() : cachedChapterTotalPageCount;

  CrossPointPosition localPos = getCurrentPosition();
  SavedProgressPosition localKoPos;
  const int tocIdx = epub->getTocIndexForSpineIndex(currentSpineIndex);
  std::string localChapterName = (tocIdx >= 0) ? epub->getTocTitle(tocIdx) : "";
  const std::string savedEpubPath = epub->getPath();

  if (!saveProgress(currentSpineIndex, currentPage, totalPages)) {
    LOG_ERR("KOSync", "Aborting sync because current progress could not be saved");
    pendingSyncSaveError = true;
    requestUpdate();
    return true;
  }

  LOG_DBG("KOSync", "Releasing epub for sync (heap before: %u)", (unsigned)ESP.getFreeHeap());
  {
    if (section) {
      nextPageNumber = section->currentPage;
    }
    discardOverlayPage();
    ImageBlock::releaseRenderCache();
    ImageBlock::setExtractor(nullptr, nullptr);
    section.reset();
    if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->releaseSdFontCaches();
    }
    // No rendering may run while the chapter mapper borrows the framebuffer.
    {
      GfxRenderer::FrameBufferLoan loan(renderer);
      localKoPos = ProgressMapper::toSavedProgress(epub, localPos);
    }
    // The destructor can no longer save the back-stack once epub is gone.
    if (footnoteDepth > 0) saveLinkStack();
    rememberBookOnceRendered();
#if CROSSPOINT_VECTOR_FONTS
    bookFontSystem.close();
#endif
    epub.reset();
  }
  LOG_DBG("KOSync", "Epub released (heap after: %u)", (unsigned)ESP.getFreeHeap());

  activityManager.replaceActivity(std::make_unique<KOReaderSyncActivity>(
      renderer, mappedInput, savedEpubPath, localPos, std::move(localKoPos), std::move(localChapterName)));
  return true;
}

void EpubReaderActivity::applyInitialOrientation() {
  ReaderActivity::applyInitialOrientation();
  appliedOrientation = SETTINGS.orientation;
}

void EpubReaderActivity::applyOrientation(const uint8_t orientation) {
  // Also runs when SETTINGS already holds the new value but this layout was
  // built for the old one — that is what an external change looks like here.
  if (SETTINGS.orientation == orientation && appliedOrientation == orientation) {
    return;
  }

  RenderLock lock(*this);
  if (section) {
    rememberCurrentContentOffset();
    cachedSpineIndex = currentSpineIndex;
    cachedChapterTotalPageCount = section->pageCount;
    nextPageNumber = section->currentPage;
  }

  if (SETTINGS.orientation != orientation) {
    SETTINGS.orientation = orientation;
    SETTINGS.saveToFile();
  }
  ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
  appliedOrientation = orientation;
  section.reset();
  discardOverlayPage();
}

void EpubReaderActivity::toggleAutoPageTurn(const uint8_t selectedPageTurnOption) {
  if (selectedPageTurnOption == 0 || selectedPageTurnOption >= std::size(PAGE_TURN_RATES)) {
    automaticPageTurnActive = false;
    return;
  }

  lastPageTurnTime = millis();
  pageTurnDuration = (1UL * 60 * 1000) / PAGE_TURN_RATES[selectedPageTurnOption];
  automaticPageTurnActive = true;

  const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
    RenderLock lock;
    if (section) {
      rememberCurrentContentOffset();
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
    }
    section.reset();
  }
}

bool EpubReaderActivity::pageTurn(bool isForwardTurn) {
  RenderLock lock;
  return pageTurnLocked(isForwardTurn);
}

bool EpubReaderActivity::pageTurnLocked(bool isForwardTurn) {
  if (!section) return false;
  if (!isForwardTurn && section->currentPage <= 0 && currentSpineIndex <= 0) return false;
  // A "Bluetooth failed" note has been read: the page this turn paints shows the title again.
  bleturner::acknowledgeLinkNote();
  clearDeferredReposition();
  if (isForwardTurn) {
    if (section->currentPage < section->pageCount - 1 || section->isBuilding() || section->isPartial()) {
      section->currentPage++;
      lastPageTurnTime = millis();
      return true;
    } else if (currentSpineIndex + 1 < epub->getSpineItemsCount()) {
      nextPageNumber = 0;
      currentSpineIndex++;
      section.reset();
      lastPageTurnTime = millis();
      return true;
    } else {
      currentSpineIndex = epub->getSpineItemsCount();
      lastPageTurnTime = millis();
      return true;
    }
  } else {
    if (section->currentPage > 0) {
      section->currentPage--;
      lastPageTurnTime = millis();
      return true;
    } else if (currentSpineIndex > 0) {
      nextPageNumber = 0;
      pendingPageJump = std::numeric_limits<uint16_t>::max();
      currentSpineIndex--;
      section.reset();
      lastPageTurnTime = millis();
      return true;
    }
  }
  return false;
}

bool EpubReaderActivity::skipPages(int amount) {
  if (!section) return false;
  bleturner::acknowledgeLinkNote();
  if (amount > 0) {
    RenderLock lock;
    clearDeferredReposition();
    nextPageNumber = 0;
    currentSpineIndex++;
    section.reset();
    return true;
  } else {
    if (section->currentPage > 0) {
      RenderLock lock;
      clearDeferredReposition();
      section->currentPage = 0;
      return true;
    } else if (currentSpineIndex > 0) {
      RenderLock lock;
      clearDeferredReposition();
      nextPageNumber = 0;
      currentSpineIndex--;
      section.reset();
      return true;
    }
  }
  return false;
}

// Show a readable error rather than silently returning from a failed open.
// Protected-book error strings come from openProtectedBook.
bool EpubReaderActivity::handleLoadFailure() {
  if (loadProgressError || loadProtectionError.empty()) {
    const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
    const StrId message = imageProgressUnavailable ? StrId::STR_IMAGE_PROGRESS_UNAVAILABLE
                          : loadProgressError      ? StrId::STR_READING_PROGRESS_UNAVAILABLE
                                                   : StrId::STR_FILE_OPEN_FAILED;
    {
      RenderLock lock;
      loadFailurePopup.showMessage("", I18N.get(message), options, 1, 0, [this](int) { finish(); });
    }
    requestUpdate();
    return true;
  }
  const std::string& perr = loadProtectionError;
  StrId msg = StrId::STR_DRM_PROTECTED_FILE;
  bool offerSync = false;
  if (perr == "access expired") {
    msg = StrId::STR_LOAN_EXPIRED;
  } else if (perr == "loan date unverified") {
    msg = StrId::STR_LOAN_TIME_UNVERIFIED;
    offerSync = true;
  }
  const char* options[2] = {I18N.get(offerSync ? StrId::STR_CLOCK_SYNC_NOW : StrId::STR_OK_BUTTON),
                            I18N.get(StrId::STR_OK_BUTTON)};
  {
    RenderLock lock;
    loadFailurePopup.showMessage("", I18N.get(msg), options, offerSync ? 2 : 1, 0, [this, offerSync](const int index) {
      if (offerSync && index == 0) {
        beginLoanTimeSync();
        return;
      }
      finish();
    });
  }
  requestUpdate();
  return true;  // stay alive; the popup's Back dismiss lands in loop()'s !epub finish
}

void EpubReaderActivity::beginLoanTimeSync() {
  connectToWifi([this](const WifiResult& result) {
    if (!result.connected()) {
      finish();
      return;
    }
    GUI.drawPopup(renderer, tr(STR_SYNCING_TIME));
    const bool synced = trustedtime::syncNow(5000);
    releaseWifi();
    if (!synced) {
      // Reopening would hit the same unverified-time refusal: offer a retry.
      const char* options[2] = {I18N.get(StrId::STR_RETRY), I18N.get(StrId::STR_OK_BUTTON)};
      {
        RenderLock lock;
        loadFailurePopup.showMessage("", I18N.get(StrId::STR_CLOCK_SYNC_FAIL), options, 2, 0, [this](const int index) {
          if (index == 0) {
            beginLoanTimeSync();
            return;
          }
          finish();
        });
      }
      requestUpdate();
      return;
    }
    APP_STATE.openEpubPath = bookPath;
    APP_STATE.saveToFile();
    activityManager.goToReader(bookPath);
  });
}

void EpubReaderActivity::render(RenderLock&& lock) {
  if (loadFailurePopup.isActive()) {
    renderer.clearScreen();
    loadFailurePopup.processRender(renderer, mappedInput);
    return;
  }
  if (cacheClearExitPending) return;
  ReaderActivity::render(std::move(lock));
}

bool EpubReaderActivity::remoteShortcut(const bool readerMenu) {
  if (!section) return false;
  automaticPageTurnActive = false;
  if (!readerMenu) {
    startClipSelection();
  } else if (usesToolbarMenu()) {
    openOverlay(Overlay::Toolbar);
  } else {
    openReaderMenu();
  }
  return true;
}

bool EpubReaderActivity::isAtEndOfBook() const { return epub && currentSpineIndex >= epub->getSpineItemsCount(); }

void EpubReaderActivity::onReturnFromEndOfBook() {
  if (epub && epub->getSpineItemsCount() > 0) {
    currentSpineIndex = epub->getSpineItemsCount() - 1;
    nextPageNumber = 0;
    pendingPageJump = std::numeric_limits<uint16_t>::max();
  }
}

// A started build runs to the end of the chapter, one bounded step per idle loop frame, so the
// parser and its page LUT are freed soon (and a radio stopped for the build comes back with no
// parser alive). Not while the radio holds the heap, and not in a spine whose background build
// failed.
bool EpubReaderActivity::backgroundBuildWanted() const {
  return section && section->isBuilding() && !bleturner::holdsHeap() && currentSpineIndex != backgroundBuildFailedSpine;
}

bool EpubReaderActivity::skipLoopDelay() {
  // The main loop holds the render lock while querying this hint. It keeps yielding while a button
  // is down: a press that starts inside a long build step gets its second debounce sample ~5 ms
  // after the step instead of after a 10 ms sleep.
  return overlay == Overlay::None && !buildHeapPaused && backgroundBuildWanted();
}

void EpubReaderActivity::renderBook() {
  currentPageLinks = {};
  if (!epub) return;
  // A radio start in flight takes ~50 KB while the stack comes up: the page waits for it rather than
  // take the heap beside it (X3: abort() in a page restore at free 22,676 B). About 20 ms, once a visit.
  bleturner::settleStart();
  // Runs under the render task's RenderLock; catches every requestUpdate()
  // exit from the overlay while its deferred chrome refresh is still pending.
  settleOverlayRefresh();

  // The old page snapshot must not compete with chapter builds for heap.
  // An open overlay gets a fresh snapshot after the new page is rendered.
  discardOverlayPage();

  const auto showPendingSyncSaveError = [this]() {
    if (!pendingSyncSaveError) return;
    pendingSyncSaveError = false;
    GUI.drawPopup(renderer, tr(STR_SAVE_PROGRESS_FAILED));
  };

  const auto showBuildError = [this](const char* message = nullptr) {
    renderer.clearScreen();
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    GUI.drawPopup(renderer, message ? message : tr(STR_INDEX_FAILED));
    automaticPageTurnActive = false;
  };

  if (currentSpineIndex < 0) currentSpineIndex = 0;
  if (currentSpineIndex > epub->getSpineItemsCount()) currentSpineIndex = epub->getSpineItemsCount();

  if (currentSpineIndex == epub->getSpineItemsCount()) {
    return;
  }

  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop += textSettings().screenMargin;
  orientedMarginLeft += textSettings().screenMargin;
  orientedMarginRight += textSettings().screenMargin;

  const uint8_t statusBarHeight = UITheme::getReaderStatusBarHeight();

  if (automaticPageTurnActive &&
      (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight())) {
    orientedMarginBottom +=
        textSettings().screenMargin + statusBarHeight + UITheme::getInstance().getMetrics().statusBarVerticalMargin;
  } else {
    // statusBarOffsetY lowers the status line toward the edge; the text follows it down.
    const int statusLane = SETTINGS.statusBarSpec().textLaneVisible(true)
                               ? std::max(0, statusBarHeight - UITheme::getStatusBarOffsetY(renderer))
                               : statusBarHeight;
    orientedMarginBottom += textSettings().screenMargin + statusLane;
  }

  const uint16_t viewportWidth = renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight;
  const uint16_t viewportHeight = renderer.getScreenHeight() - orientedMarginTop - orientedMarginBottom;
  buildViewportWidth = viewportWidth;
  buildViewportHeight = viewportHeight;

  const ReaderRenderSpec renderSpec = readerTextRenderSpec(viewportWidth, viewportHeight);

  const auto ensureImageIdentity = [this]() {
    if (imageIdentitySpineIndex == currentSpineIndex) return true;
    TaskWatchdogYield watchdog;
    if (!epub->getItemContentIdentity(
            epub->getSpineItem(currentSpineIndex).href, imageIdentityCrc, imageIdentitySize,
            [](void* context) { static_cast<TaskWatchdogYield*>(context)->tick(); }, &watchdog))
      return false;
    imageIdentitySpineIndex = currentSpineIndex;
    return true;
  };
  const auto ensureCachedHtmlIdentity = [this, &ensureImageIdentity]() {
    if (verifiedLegacyHtmlSpineIndex == currentSpineIndex) return true;
    if (!ensureImageIdentity()) return false;
    uint32_t expectedCrc = imageIdentityCrc;
    uint32_t expectedSize = imageIdentitySize;
    const auto href = epub->getSpineItem(currentSpineIndex).href;
    if (epub->isItemEncrypted(href)) {
      GfxRenderer::FrameBufferLoan loan(renderer);
      TaskWatchdogYield watchdog;
      if (!epub->getItemPlaintextIdentity(
              href, expectedCrc, expectedSize, [](void* context) { static_cast<TaskWatchdogYield*>(context)->tick(); },
              &watchdog))
        return false;
    }
    const std::string html = epub->getCachePath() + "/html/" + std::to_string(currentSpineIndex) + ".html";
    HalFile file;
    if (!Storage.openFileForRead("ERS", html, file) || file.size() != expectedSize) return false;
    uint8_t buffer[64];
    uint32_t crc = 0;
    size_t remaining = expectedSize;
    TaskWatchdogYield watchdog;
    while (remaining) {
      watchdog.tick();
      const size_t chunk = std::min(remaining, sizeof(buffer));
      const int read = file.read(buffer, chunk);
      if (read <= 0 || static_cast<size_t>(read) > chunk) return false;
      crc = esp_rom_crc32_le(crc, buffer, static_cast<uint32_t>(read));
      remaining -= static_cast<size_t>(read);
    }
    if (!file.close() || crc != expectedCrc) return false;
    verifiedLegacyHtmlSpineIndex = currentSpineIndex;
    return true;
  };
  const auto resolveLegacyImage = [this,
                                   &ensureCachedHtmlIdentity](const Page& page) -> std::optional<ImageSourcePosition> {
    for (const auto& element : page.elements) {
      if (element->getTag() == TAG_PageBorderBox || element->getTag() == TAG_PageHorizontalRule) continue;
      if (element->getTag() != TAG_PageImage) return std::nullopt;
      const auto& image = static_cast<const PageImage&>(*element).getImageBlock();
      if (image.getSourcePosition() || !ensureCachedHtmlIdentity()) return std::nullopt;
      GfxRenderer::FrameBufferLoan loan(renderer);
      TaskWatchdogYield watchdog;
      return legacyImageSource::findUnique(
          *epub, epub->getSpineItem(currentSpineIndex).href, image.getSourcePath(),
          [](void* context) { static_cast<TaskWatchdogYield*>(context)->tick(); }, &watchdog);
    }
    return std::nullopt;
  };

  if (!section) {
    idlePrewarmOffset = 0;
    validatedLegacyImagePage = -1;
    const auto filepath = epub->getSpineItem(currentSpineIndex).href;
    LOG_DBG("ERS", "Loading file: %s, index: %d", filepath.c_str(), currentSpineIndex);
#if FREEINK_DEVICE_PICCO
    invalidateRasterCache();
#endif
    section = std::unique_ptr<Section>(new Section(epub, currentSpineIndex, renderer));
    partialRebuildStartFailed = false;

    const auto cacheResult = section->loadSectionFile(renderSpec);
    if (cacheResult == sectionCache::LoadResult::Unavailable) {
      pageReadFailed = true;
      section.reset();
      showBuildError(tr(STR_PAGE_LOAD_ERROR));
      return;
    }
    const bool cacheLoaded = cacheResult == sectionCache::LoadResult::Loaded;
    if ((legacyProgressSize || cachedImagePosition) && section->hasUnresolvedBuildFile()) {
      pageReadFailed = true;
      section.reset();
      showBuildError(tr(STR_READING_PROGRESS_UNAVAILABLE));
      return;
    }
    if (!cacheLoaded && cachedUnanchoredImage && currentSpineIndex == cachedSpineIndex) {
      pageReadFailed = true;
      section.reset();
      showBuildError(tr(STR_IMAGE_PROGRESS_UNAVAILABLE));
      return;
    }
    if (!cacheLoaded && legacyProgressSize && currentSpineIndex == cachedSpineIndex) {
      auto oldPage = section->loadOldLayoutPage(renderSpec, nextPageNumber);
      const bool freshChapterStart = !oldPage && nextPageNumber == 0 && section->isSectionDefinitelyAbsent();
      if ((!oldPage && !freshChapterStart) ||
          !ProgressFile::preserve(epub->getCachePath(), legacyProgress, legacyProgressSize)) {
        pageReadFailed = true;
        section.reset();
        showBuildError(tr(STR_READING_PROGRESS_UNAVAILABLE));
        return;
      }
      legacyRebuildPending = true;
      if (oldPage) {
        bool startsWithImage = false;
        for (const auto& element : oldPage->elements) {
          if (element->getTag() == TAG_PageBorderBox || element->getTag() == TAG_PageHorizontalRule) continue;
          startsWithImage = element->getTag() == TAG_PageImage;
          break;
        }
        if (startsWithImage) {
          auto source = oldPage->leadingImageSourcePosition();
          if (!source) source = resolveLegacyImage(*oldPage);
          if (!cachedVisibleTextOffset) cachedVisibleTextOffset = oldPage->visibleTextOffset;
          if (*cachedVisibleTextOffset != oldPage->visibleTextOffset || !source ||
              !ensureCachedHtmlIdentity()) {
            pageReadFailed = true;
            section.reset();
            showBuildError(tr(STR_IMAGE_PROGRESS_UNAVAILABLE));
            return;
          }
          cachedImagePosition =
              ProgressFile::ImagePosition{source->offset, source->occurrence, imageIdentityCrc, imageIdentitySize};
          const int previousCount = legacyProgressSize >= 6 ? legacyProgress[4] | (legacyProgress[5] << 8) : 0;
          if (!EpubReaderUtils::saveProgress(*epub, currentSpineIndex, nextPageNumber, previousCount,
                                             cachedVisibleTextOffset, cachedImagePosition)) {
            pageReadFailed = true;
            section.reset();
            showBuildError(tr(STR_READING_PROGRESS_UNAVAILABLE));
            return;
          }
          legacyProgressSize = 0;
          legacyRebuildPending = false;
        } else {
          // Persist the source position before a successful rebuild can
          // retire the old layout that gave meaning to the page number.
          if (!cachedVisibleTextOffset) cachedVisibleTextOffset = oldPage->visibleTextOffset;
          const int previousCount = legacyProgressSize >= 6 ? legacyProgress[4] | (legacyProgress[5] << 8) : 0;
          if (!EpubReaderUtils::saveProgress(*epub, currentSpineIndex, nextPageNumber, previousCount,
                                             cachedVisibleTextOffset)) {
            pageReadFailed = true;
            section.reset();
            showBuildError(tr(STR_READING_PROGRESS_UNAVAILABLE));
            return;
          }
          legacyProgressSize = 0;
          legacyRebuildPending = false;
        }
      }
    }
    if (cacheLoaded) {
      cachedChapterTotalPageCount = 0;
      cachedVisibleTextOffset.reset();
    }
    const bool cacheComplete = cacheLoaded && !section->isPartial();
    const bool explicitOffsetJump = pendingOffsetJump.has_value();
    const auto imageJump = !explicitOffsetJump && !pendingPageJump && !pendingPercentJump && pendingAnchor.empty() &&
                                   currentSpineIndex == cachedSpineIndex
                               ? cachedImagePosition
                               : std::nullopt;
    std::optional<uint16_t> imagePage;
    if (imageJump) {
      if ((cacheLoaded || section->hasHtmlCache()) && !ensureCachedHtmlIdentity()) {
        pageReadFailed = true;
        section.reset();
        showBuildError(tr(STR_IMAGE_PROGRESS_UNAVAILABLE));
        return;
      }
      const ImageSourcePosition target{imageJump->sourceOffset, imageJump->occurrence};
      section->setImageTarget(target);
      const auto matchesPage = [&](uint16_t i, bool& failed) {
        auto page = section->loadPage(i);
        if (!page) {
          failed = true;
          return false;
        }
        if (page->containsImageSourcePosition(target)) return true;
        if (i == nextPageNumber) {
          const auto legacy = resolveLegacyImage(*page);
          if (legacy && *legacy == target) {
            validatedLegacyImagePage = i;
            return true;
          }
        }
        return false;
      };
      bool readFailed = false;
      if (nextPageNumber >= 0 && nextPageNumber < section->pageCount &&
          matchesPage(static_cast<uint16_t>(nextPageNumber), readFailed))
        imagePage = static_cast<uint16_t>(nextPageNumber);
      TaskWatchdogYield searchWatchdog;
      for (uint16_t i = 0; !readFailed && !imagePage && i < section->pageCount; ++i) {
        searchWatchdog.tick();
        if (i != nextPageNumber && matchesPage(i, readFailed)) imagePage = i;
      }
      if (readFailed) {
        pageReadFailed = true;
        section->stopBuildAfterReadFailure();
        section.reset();
        showBuildError(tr(STR_PAGE_LOAD_ERROR));
        return;
      }
      if (cacheComplete && !imagePage) {
        pageReadFailed = true;
        section.reset();
        showBuildError(tr(STR_IMAGE_PROGRESS_UNAVAILABLE));
        return;
      }
    }
    const std::optional<uint32_t> offsetJump =
        explicitOffsetJump ? pendingOffsetJump
        : (pendingPageJump.has_value() || !pendingAnchor.empty() || currentSpineIndex != cachedSpineIndex)
            ? std::nullopt
            : cachedVisibleTextOffset;
    if (!cacheComplete) {
      if (section->isPartial()) {
        LOG_DBG("ERS", "Partial cache found (%d pages), resuming build...", section->pageCount);
      } else {
        LOG_DBG("ERS", "Cache not found, building...");
      }

      const bool needsFullBuild = pendingPercentJump;
      if (needsFullBuild) {
        GUI.drawPopup(renderer, tr(STR_INDEXING));
        pagesUntilFullRefresh = 1;
        const auto popupFn = [this]() {
          if (renderer.hasFrameBuffer()) GUI.drawPopup(renderer, tr(STR_INDEXING));
        };
        if (!makeRoomForChapterBuild()) {
          if (imageJump) pageReadFailed = true;
          section.reset();
          showBuildError(tr(STR_BT_BUILD_REFUSED));
          return;
        }
        GfxRenderer::FrameBufferLoan loan(renderer);
        if (!section->createSectionFile(renderSpec, popupFn)) {
          if (imageJump) pageReadFailed = true;
          LOG_ERR("ERS", "Failed to persist page data to SD");
          section.reset();
          loan.end();
          showBuildError();
          return;
        }
        loan.end();
      } else {
        const int target = pendingPageJump.has_value() ? *pendingPageJump : (nextPageNumber < 0 ? 0 : nextPageNumber);
        const bool anchorJump = !pendingAnchor.empty();

        bool partialAnchorAvailable = false;
        if (section->isPartial() && anchorJump && !imageJump) {
          const auto anchor = section->getPageForAnchor(pendingAnchor);
          switch (anchor.status) {
            case sectionCache::AnchorStatus::Found:
              partialAnchorAvailable = true;
              break;
            case sectionCache::AnchorStatus::NotFound:
              break;
            case sectionCache::AnchorStatus::Unavailable:
              pageReadFailed = true;
              section->stopBuildAfterReadFailure();
              section.reset();
              showBuildError(tr(STR_PAGE_LOAD_ERROR));
              return;
          }
        }
        if (section->isPartial() &&
            (imageJump    ? imagePage.has_value()
             : anchorJump ? partialAnchorAvailable
                          : target + PARTIAL_REBUILD_START_MARGIN < static_cast<int>(section->pageCount))) {
          LOG_DBG("ERS", "Partial covers target %d of %d; deferring extension build", target, section->pageCount);
        } else {
          const size_t spineBytes =
              epub->getCumulativeSpineItemSize(currentSpineIndex) -
              (currentSpineIndex > 0 ? epub->getCumulativeSpineItemSize(currentSpineIndex - 1) : 0);
          bool showPopup;
          if (anchorJump) {
            showPopup = spineBytes > BUILD_POPUP_BYTE_THRESHOLD;
          } else {
            const bool willInflate = !section->hasHtmlCache();
            const bool targetAvailable = target < static_cast<int>(section->pageCount);
            showPopup = !targetAvailable && ((spineBytes > BUILD_POPUP_BYTE_THRESHOLD && willInflate) ||
                                             target > BUILD_POPUP_PAGE_THRESHOLD);
          }
          if (showPopup) {
            GUI.drawPopup(renderer, tr(STR_INDEXING));
            pagesUntilFullRefresh = 1;
          }
          buildPopupPending = !showPopup;
          // Section (re)builds are the heap-hungriest path (per-word
          // allocations for the whole section). Under TTF heap pressure, shed
          // every rebuildable font cache first — dropped glyphs re-fault on
          // demand after the build. Skipped for cpfont/builtin reading: the
          // release drops the persistent advance table and mini tables, which
          // would force SD metric re-reads on every fresh chapter for no gain.
          if (renderer.getTtfFonts().count(renderSpec.fontId) != 0) {
            if (auto* fcm = renderer.getFontCacheManager()) {
              fcm->releaseSdFontCaches();
            }
          }
          if (!makeRoomForChapterBuild()) {
            if (imageJump) pageReadFailed = true;
            section.reset();
            buildPopupPending = false;
            showBuildError(tr(STR_BT_BUILD_REFUSED));
            return;
          }
          LOG_DBG("ERS", "Heap before section build: %u (max block %u)", (unsigned)ESP.getFreeHeap(),
                  (unsigned)ESP.getMaxAllocHeap());
          const unsigned long buildStartMs = millis();
          bool started;
          {
            GfxRenderer::FrameBufferLoan loan(renderer);
            started = section->startBuild(renderSpec, [this] { showBuildPopup(renderer, pagesUntilFullRefresh); });
          }
          if (!started) {
            if (imageJump) pageReadFailed = true;
            LOG_ERR("ERS", "Failed to start section build");
            const bool slotUnavailable = section->isSlotUnavailable();
            section.reset();
            buildPopupPending = false;
            showBuildError(slotUnavailable ? tr(STR_READING_CACHE_UNAVAILABLE) : nullptr);
            return;
          }
          // Consecutive image-only pages can share a text offset. If the last
          // page built has the saved offset, build far enough to check the
          // saved page number before resolving that tie.
          const auto needSavedPageForOffset = [&]() {
            if (explicitOffsetJump || !offsetJump || section->pageCount == 0 ||
                static_cast<int>(section->pageCount) > target)
              return false;
            const auto lastOffset = section->getVisibleTextOffsetForPage(section->pageCount - 1);
            return lastOffset && *lastOffset == *offsetJump;
          };
          // A partial cache was checked above; an old layout cannot resolve new page numbers.
          while (!section->isBuildComplete() &&
                 (imageJump    ? !section->imageTargetPage()
                  : anchorJump ? !section->findAnchorDuringBuild(pendingAnchor)
                  : offsetJump.has_value()
                      ? !section->buildReachedVisibleTextOffset(*offsetJump) || needSavedPageForOffset()
                      : static_cast<int>(section->pageCount) <= target)) {
            if (buildPopupPending && millis() - buildStartMs >= BUILD_POPUP_DEADLINE_MS) {
              showBuildPopup(renderer, pagesUntilFullRefresh);
            }
            // The render lock is held for the whole build, so the main loop
            // cannot power the EEGO A4 panel down; left powered it fuzzes.
            if (BoardConfig::isEegoA4()) display.controllerIdle();
            if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
              if (imageJump) pageReadFailed = true;
              LOG_ERR("ERS", "Failed during incremental section build");
              section.reset();
              buildPopupPending = false;
              showBuildError();
              return;
            }
          }
          buildPopupPending = false;
          if (imageJump && !imagePage) imagePage = section->imageTargetPage();
        }
      }
    } else {
      LOG_DBG("ERS", "Cache found, skipping build...");
    }

    if (pendingPageJump.has_value()) {
      section->currentPage = *pendingPageJump;
      pendingPageJump.reset();
    } else {
      section->currentPage = nextPageNumber;
      if (section->currentPage < 0) section->currentPage = 0;
    }

    if (imageJump) {
      if (!imagePage) {
        pageReadFailed = true;
        section.reset();
        showBuildError(tr(STR_IMAGE_PROGRESS_UNAVAILABLE));
        return;
      }
      section->currentPage = *imagePage;
      currentPageImagePosition = imageJump;
      currentImageSpineIndex = currentSpineIndex;
      clearDeferredReposition(true);
    } else if (offsetJump.has_value()) {
      const auto savedPageOffset =
          !explicitOffsetJump && section->currentPage >= 0 && section->currentPage < section->pageCount
              ? section->getVisibleTextOffsetForPage(static_cast<uint16_t>(section->currentPage))
              : std::nullopt;
      if (savedPageOffset && *savedPageOffset == *offsetJump) {
        clearDeferredReposition();
      } else if (const auto offsetPage = section->getPageForVisibleTextOffset(*offsetJump)) {
        section->currentPage = *offsetPage;
        clearDeferredReposition();
      }
    }
    if (explicitOffsetJump) {
      clearDeferredReposition();
    }
    pendingOffsetJump.reset();

    if (!pendingAnchor.empty()) {
      const auto anchor = section->findAnchor(pendingAnchor);
      switch (anchor.status) {
        case sectionCache::AnchorStatus::Found:
          section->currentPage = anchor.page;
          LOG_DBG("ERS", "Resolved anchor '%s' to page %d", pendingAnchor.c_str(), anchor.page);
          break;
        case sectionCache::AnchorStatus::NotFound:
          break;
        case sectionCache::AnchorStatus::Unavailable:
          pageReadFailed = true;
          section->stopBuildAfterReadFailure();
          section.reset();
          showBuildError(tr(STR_PAGE_LOAD_ERROR));
          return;
      }
      pendingAnchor.clear();
    }

    if (pendingPercentJump && section->pageCount > 0) {
      int newPage = static_cast<int>(pendingSpineProgress * static_cast<float>(section->pageCount));
      if (newPage >= section->pageCount) newPage = section->pageCount - 1;
      section->currentPage = newPage;
      pendingPercentJump = false;
    }
  }

  // The two loops below build on until the page to show exists.
  if ((section->isPartial() || section->isBuilding()) && section->currentPage >= static_cast<int>(section->pageCount) &&
      !makeRoomForChapterBuild()) {
    section.reset();
    showBuildError(tr(STR_BT_BUILD_REFUSED));
    return;
  }
  if (section->isPartial() && section->currentPage >= static_cast<int>(section->pageCount)) {
    GUI.drawPopup(renderer, tr(STR_INDEXING));
    pagesUntilFullRefresh = 1;
  }
  while (section->isPartial() && section->currentPage >= static_cast<int>(section->pageCount)) {
    if (!section->isBuilding() && !section->startBuild(renderSpec)) {
      LOG_ERR("ERS", "Failed to start partial extension build");
      const bool slotUnavailable = section->isSlotUnavailable();
      section.reset();
      showBuildError(slotUnavailable ? tr(STR_READING_CACHE_UNAVAILABLE) : nullptr);
      return;
    }
    while (!section->isBuildComplete() && section->currentPage >= static_cast<int>(section->pageCount)) {
#if FREEINK_DEVICE_EEGO_A4
      display.controllerIdle();
#endif
      if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
        LOG_ERR("ERS", "Failed during incremental section build");
        section.reset();
        showBuildError();
        return;
      }
    }
  }
  if (section->isBuilding()) {
    while (!section->isBuildComplete() && section->currentPage >= static_cast<int>(section->pageCount)) {
#if FREEINK_DEVICE_EEGO_A4
      display.controllerIdle();
#endif
      if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
        LOG_ERR("ERS", "Failed during incremental section build");
        section.reset();
        showBuildError();
        return;
      }
    }
  }

  if (!section->isBuilding() && section->pageCount > 0 &&
      section->currentPage >= static_cast<int>(section->pageCount)) {
    section->currentPage = section->pageCount - 1;
  }

  applyDeferredReposition();

  renderer.clearScreen();

  if (section->pageCount == 0) {
    LOG_DBG("ERS", "No pages to render");
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_EMPTY_CHAPTER), true, EpdFontFamily::BOLD);
    renderStatusBar();
    renderer.displayBuffer();
    pageBufferStale = false;
    automaticPageTurnActive = false;
    showPendingSyncSaveError();
    return;
  }

  if (section->currentPage < 0 || section->currentPage >= section->pageCount) {
    LOG_DBG("ERS", "Page out of bounds: %d (max %d)", section->currentPage, section->pageCount);
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_OUT_OF_BOUNDS), true, EpdFontFamily::BOLD);
    renderStatusBar();
    renderer.displayBuffer();
    automaticPageTurnActive = false;
    showPendingSyncSaveError();
    return;
  }

  updateBookmarkFlag();

  {
#if FREEINK_DEVICE_PICCO && defined(SIMULATOR)
    const auto pageLoadStarted = millis();
#endif
    std::unique_ptr<Page> decodedPage;
    Page* p = nullptr;
    const uint8_t* cachedPixels = nullptr;
#if FREEINK_DEVICE_PICCO
    // The raster already owns the page body. The empty Page carries only
    // the verified offset through the normal progress and display path.
    std::optional<Page> rasterPage;
    if (!section->isBuilding() && !CLIPPINGS.hasClippings()) {
      synchronizeRasterSettings();
      if (const auto* entry = rasterCache.find(section->currentPage)) {
        cachedPixels = entry->pixels.get();
        if (entry->visibleTextOffset) {
          rasterPage.emplace().visibleTextOffset = *entry->visibleTextOffset;
          p = &*rasterPage;
#if defined(SIMULATOR)
          LOG_DBG("ERS", "Page raster: reused text offset page=%d", section->currentPage);
#endif
        }
      }
      const auto internalHeap = HalMemory::getInternalHeap();
      if (rasterPreparedPage && (internalHeap.freeBytes < RASTER_PREPARED_FREE_RESERVE ||
                                 internalHeap.largestBlockBytes < RASTER_PREPARED_BLOCK_RESERVE)) {
        rasterPreparedPage.reset();
        rasterPreparedPageNumber = -1;
      }
      if (!p && rasterPreparedPage && rasterPreparedPageNumber == section->currentPage &&
          rasterCache.contains(section->currentPage)) {
        decodedPage = std::move(rasterPreparedPage);
        p = decodedPage.get();
        rasterPreparedPageNumber = -1;
#if defined(SIMULATOR)
        LOG_DBG("ERS", "Page raster: reused prepared page=%d", section->currentPage);
#endif
      }
      if (!p && rasterPendingEntry && rasterPendingEntry->page == section->currentPage) {
        // An early turn can use the decoded page even when its pixels aren't ready.
        if (internalHeap.freeBytes >= RASTER_PREPARED_FREE_RESERVE &&
            internalHeap.largestBlockBytes >= RASTER_PREPARED_BLOCK_RESERVE) {
          decodedPage = std::move(rasterPendingPage);
          p = decodedPage.get();
#if defined(SIMULATOR)
          LOG_DBG("ERS", "Page raster: reused pending page=%d", section->currentPage);
#endif
        }
        rasterPendingPage.reset();
        rasterPendingEntry = nullptr;
        rasterStage = RasterStage::None;
      }
    }
#endif
    if (!p) {
      decodedPage = section->loadPage(section->currentPage);
      p = decodedPage.get();
#if FREEINK_DEVICE_PICCO && defined(SIMULATOR)
      LOG_DBG("ERS", "Raster study: foreground_load=%lums", millis() - pageLoadStarted);
#endif
    }
    if (!p) {
      LOG_ERR("ERS", "Failed to load page; preserving section cache");
      automaticPageTurnActive = false;
      pageReadFailed = true;
      nextPageNumber = section->currentPage;
      section->stopBuildAfterReadFailure();
      section.reset();
      renderer.clearScreen();
      renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
      renderer.displayBuffer();
      showPendingSyncSaveError();
      return;
    }
    currentPageVisibleOffset = p->visibleTextOffset;
    currentPageUnanchoredImage = false;
    for (const auto& element : p->elements) {
      if (element->getTag() == TAG_PageBorderBox || element->getTag() == TAG_PageHorizontalRule) continue;
      currentPageUnanchoredImage = element->getTag() == TAG_PageImage &&
                                   !static_cast<const PageImage&>(*element).getImageBlock().getSourcePosition();
      break;
    }
    const bool retainsImage = currentImageSpineIndex == currentSpineIndex && currentPageImagePosition &&
                              (p->containsImageSourcePosition(
                                   {currentPageImagePosition->sourceOffset, currentPageImagePosition->occurrence}) ||
                               (currentPageUnanchoredImage && validatedLegacyImagePage == section->currentPage));
    if (retainsImage) currentPageUnanchoredImage = false;
    if (!retainsImage) {
      currentPageImagePosition.reset();
      currentImageSpineIndex = -1;
      auto source = p->leadingImageSourcePosition();
      if (!source && currentPageUnanchoredImage) {
        if (!ensureCachedHtmlIdentity()) {
          pageReadFailed = true;
          section->stopBuildAfterReadFailure();
          section.reset();
          showBuildError(tr(STR_IMAGE_PROGRESS_UNAVAILABLE));
          return;
        }
        source = resolveLegacyImage(*p);
        if (source) validatedLegacyImagePage = section->currentPage;
      }
      if (source) {
        if (!ensureCachedHtmlIdentity()) {
          pageReadFailed = true;
          section->stopBuildAfterReadFailure();
          section.reset();
          showBuildError(tr(STR_IMAGE_PROGRESS_UNAVAILABLE));
          return;
        }
        if (!ensureImageIdentity()) {
          pageReadFailed = true;
          section->stopBuildAfterReadFailure();
          section.reset();
          showBuildError(tr(STR_PAGE_LOAD_ERROR));
          return;
        }
        currentPageImagePosition =
            ProgressFile::ImagePosition{source->offset, source->occurrence, imageIdentityCrc, imageIdentitySize};
        currentImageSpineIndex = currentSpineIndex;
        currentPageUnanchoredImage = false;
      }
    }
    currentPageFootnotes = std::move(p->footnotes);
    currentPageLinks = std::move(p->links);
    currentPageLinkMarginLeft = orientedMarginLeft;
    currentPageLinkMarginTop = orientedMarginTop;

    const auto start = millis();
    if (cachedPixels && p->hasImages()) cachedPixels = nullptr;
    renderContents(*p, orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft, cachedPixels);
    LOG_DBG("ERS", "Rendered page in %dms", millis() - start);
    lastRenderCompleteMs = millis();
#if FREEINK_DEVICE_PICCO && defined(SIMULATOR)
    if (lastPageTurnTime != 0) {
      LOG_DBG("ERS", "Raster study: request_to_render_end=%lums", lastRenderCompleteMs - lastPageTurnTime);
    }
#endif
    pageReadFailed = false;
    markPageRendered();
  }

  const int estimatedPageCount = section->estimatedTotalPages();
  bool progressSaveFailed = false;
  if (currentSpineIndex != lastSavedSpineIndex || section->currentPage != lastSavedPage ||
      estimatedPageCount != lastSavedPageCount || currentPageVisibleOffset != lastSavedVisibleTextOffset ||
      currentPageImagePosition != lastSavedImagePosition) {
    if (saveProgress(currentSpineIndex, section->currentPage, estimatedPageCount)) {
      lastSavedSpineIndex = currentSpineIndex;
      lastSavedPage = section->currentPage;
      lastSavedPageCount = estimatedPageCount;
      lastSavedVisibleTextOffset = currentPageVisibleOffset;
      lastSavedImagePosition = currentPageImagePosition;
    } else {
      progressSaveFailed = true;
      automaticPageTurnActive = false;
    }
  }

  showPendingSyncSaveError();

  if (pendingScreenshot) {
    pendingScreenshot = false;
    ScreenshotUtil::takeScreenshot(renderer);
  }

  if (showBookmarkMessage) {
    GUI.drawPopup(renderer, bookmarkUnavailable ? tr(STR_BOOKMARK_LOCATION_UNAVAILABLE)
                            : bookmarkRemoved   ? tr(STR_BOOKMARK_REMOVED)
                                                : tr(STR_BOOKMARK_ADDED));
  }

  if (showDictionaryMessage) {
    GUI.drawPopup(renderer, tr(STR_DICT_NO_DICT_SET));
  }

  // Glyphs of a damaged .cpfont draw as blanks; say why, once per loaded font.
  if (SdCardFont::takeCorruptGlyphNotice()) {
    showFontDamagedMessage = true;
    fontDamagedMessageTime = millis();
  }
  if (showFontDamagedMessage) {
    GUI.drawPopup(renderer, tr(STR_FONT_DAMAGED));
  }

  if (showClippingMessage) {
    GUI.drawPopup(renderer, I18N.get(clippingMessage));
  }

  pageBufferStale = false;  // the page is back in the framebuffer

  // Toolbar menu: overlay the toolbar / panel on top of the freshly rendered page.
  if (overlay != Overlay::None && usesToolbarMenu()) {
    // The page just re-rendered under the overlay: refresh the snapshot that
    // backs panel->toolbar restores (any previous copy is stale).
    overlayPageStored = renderer.storeBwBuffer();
    ++overlayPaintsAfterRender;
    renderOverlay();
    // An open option picker rides on top of the freshly drawn panel.
    if (overlayPopup.isActive()) overlayPopup.render(renderer);
    // FAST, same as openOverlay: HALF's inverting pass flashes the sheet
    // (white, in night mode) on every repaint under an open panel. Any AA
    // residue a FAST differential leaves under the chrome has not shown in
    // practice; restore a HALF cleanup here if text ever visibly ghosts
    // through the sheet (see #2190 for the mechanism).
    pushOverlayRefresh();
  }
  if (progressSaveFailed) GUI.drawPopup(renderer, tr(STR_SAVE_PROGRESS_FAILED));
}

void EpubReaderActivity::onEndOfBookRendered() {
  automaticPageTurnActive = false;
  // Home reads this position as a finished book (100%).
  if (epub && !lastSavedAtEnd && !saveProgress(currentSpineIndex, 0, 0)) {
    LOG_ERR("ERS", "Failed to save end-of-book progress");
  }
  if (pendingSyncSaveError) {
    pendingSyncSaveError = false;
    GUI.drawPopup(renderer, tr(STR_SAVE_PROGRESS_FAILED));
  }
}

bool EpubReaderActivity::applyDeferredReposition() {
  if ((!cachedVisibleTextOffset.has_value() && cachedChapterTotalPageCount == 0) || !section || section->isBuilding()) {
    return false;
  }
  bool changed = false;
  if (currentSpineIndex == cachedSpineIndex) {
    int newPage = section->currentPage;
    bool mappedOffset = false;
    if (cachedVisibleTextOffset.has_value()) {
      if (const auto offsetPage = section->getPageForVisibleTextOffset(*cachedVisibleTextOffset)) {
        newPage = *offsetPage;
        mappedOffset = true;
      }
    }
    if (!mappedOffset && cachedChapterTotalPageCount > 0 && section->pageCount != cachedChapterTotalPageCount) {
      const float progress = static_cast<float>(section->currentPage) / static_cast<float>(cachedChapterTotalPageCount);
      newPage = static_cast<int>(progress * static_cast<float>(section->pageCount));
    }
    if (newPage < 0) newPage = 0;
    if (section->pageCount > 0 && newPage >= static_cast<int>(section->pageCount)) {
      newPage = section->pageCount - 1;
    }
    if (newPage != section->currentPage) {
      section->currentPage = newPage;
      changed = true;
    }
  }
  clearDeferredReposition();
  return changed;
}

void EpubReaderActivity::clearDeferredReposition(bool retainImage) {
  cachedChapterTotalPageCount = 0;
  cachedVisibleTextOffset.reset();
  cachedImagePosition.reset();
  cachedUnanchoredImage = false;
  if (!retainImage) {
    currentPageImagePosition.reset();
    currentImageSpineIndex = -1;
    validatedLegacyImagePage = -1;
  }
}

bool EpubReaderActivity::saveProgress(int spineIndex, int currentPage, int pageCount) {
  if (pageReadFailed) return false;
  std::optional<uint32_t> offset;
  if (section && spineIndex == currentSpineIndex && currentPage >= 0 && currentPage < section->pageCount) {
    offset = (currentPage == section->currentPage && currentPageVisibleOffset.has_value())
                 ? currentPageVisibleOffset
                 : section->getVisibleTextOffsetForPage(static_cast<uint16_t>(currentPage));
  }
  const auto image = section && spineIndex == currentSpineIndex && currentPage == section->currentPage &&
                             currentImageSpineIndex == spineIndex
                         ? currentPageImagePosition
                         : std::nullopt;
  const bool unanchoredImage = section && spineIndex == currentSpineIndex && currentPage == section->currentPage &&
                               currentPageUnanchoredImage;
  // Merely opening an ambiguous old image must not alter its original record.
  // A later position must be source-anchored before it can replace that record.
  if (unanchoredImage && legacyProgressSize >= 4 && spineIndex == (legacyProgress[0] | (legacyProgress[1] << 8)) &&
      currentPage == (legacyProgress[2] | (legacyProgress[3] << 8)))
    return true;
  // New section slots may be reused after a CSS generation change. Never
  // create a progress record that only an unowned page number can interpret.
  if (!offset || unanchoredImage) return false;
  if (legacyProgressSize && (legacyRebuildPending || !unanchoredImage)) {
    if (!ProgressFile::preserve(epub->getCachePath(), legacyProgress, legacyProgressSize)) return false;
  }
  const bool saved = EpubReaderUtils::saveProgress(*epub, spineIndex, currentPage, pageCount, offset, image,
                                                   unanchoredImage);
  if (saved) {
    legacyProgressSize = 0;
    legacyRebuildPending = false;
  }
  // A failed replacement may have removed the old file. Retry even if the
  // reader returns to the last position that was successfully saved.
  if (!saved) lastSavedSpineIndex = -1;
  return saved;
}

void EpubReaderActivity::rememberCurrentContentOffset() {
  cachedVisibleTextOffset.reset();
  cachedImagePosition = currentPageImagePosition;
  cachedUnanchoredImage = currentPageUnanchoredImage;
  if (section && section->currentPage >= 0 && section->currentPage < section->pageCount) {
    cachedVisibleTextOffset = section->getVisibleTextOffsetForPage(static_cast<uint16_t>(section->currentPage));
  }
}

void EpubReaderActivity::renderContents(const Page& page, const int orientedMarginTop, const int orientedMarginRight,
                                        const int orientedMarginBottom, const int orientedMarginLeft,
                                        [[maybe_unused]] const uint8_t* cachedPixels) {
  const ReaderUtils::ReaderRefreshScope readerRefresh;
  const auto t0 = millis();
  const int fontId = textSettings().getReaderFontId();
  ImageBlock::clearRenderFailures();

  struct PxcSlotGuard {
    ~PxcSlotGuard() { ImageBlock::releaseRenderCache(); }
  } pxcSlotGuard;

  auto* fcm = renderer.getFontCacheManager();
  auto scope = fcm->createPrewarmScope();
#if FREEINK_DEVICE_PICCO
  if (!cachedPixels)
#endif
    page.render(renderer, fontId, orientedMarginLeft, orientedMarginTop);
  // Share the chapter lookup between the scan and draws of this page only.
  std::optional<std::string> chapterTitle;
  // Scan the status bar too: a CJK book/chapter title redirected to the SD
  // fallback font joins the page's single batch prewarm instead of triggering
  // its own SD pass after the scope ends.
  renderStatusBar(&chapterTitle);
  scope.endScanAndPrewarm();
  const auto tPrewarm = millis();

  // Black & White images: the page turns as plain B/W, images dither in the
  // B/W pass and text keeps its usual anti-aliasing.
  const bool imageGrayscale = SETTINGS.imageRendering != CrossPointSettings::IMAGES_DISPLAY_BW;
  struct DitherScope {
    GfxRenderer& renderer;
    ~DitherScope() { renderer.setDitherImagesInBw(false); }
  } ditherScope{renderer};
  renderer.setDitherImagesInBw(!imageGrayscale);
  const bool pageHasImages = imageGrayscale && page.hasImages();
  // Images keep every gray level on panels that otherwise render the text
  // overlay with fewer.
  struct FullToneScope {
    ~FullToneScope() { display.setOverlayFullTone(false); }
  } fullToneScope;
  display.setOverlayFullTone(pageHasImages);
  const bool pageHasImagesNeedingDecode = pageHasImages && page.hasImagesNeedingDecode();
  const bool manualRefreshPending = forcedRefreshPending;
  forcedRefreshPending = false;
  const bool cleanImageBasePending = manualRefreshPending || pagesUntilFullRefresh <= 1;
  const bool needsTextGrayscale = textSettings().textAntiAliasing;
  const bool needsAnyGrayscale = needsTextGrayscale || pageHasImages;
  const bool absoluteImageGrayscale =
      pageHasImages && !gpio.deviceIsX3() &&
      (display.getController() == HalDisplay::Controller::UC8279 || BoardConfig::isPicco()) &&
      renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Absolute).supported();
  const auto grayscale = renderer.grayscaleCapabilities(absoluteImageGrayscale ? HalDisplay::GrayscaleMode::Absolute
                                                                               : HalDisplay::GrayscaleMode::Overlay);
  const bool tiledGrayscale = needsAnyGrayscale && grayscale.stripUploads;
  // Paper Mono only (no other panel combines): defer the B/W base activation so
  // the gray planes join it in a single waveform. Displaying the base
  // separately makes the gray pass re-drive the whole text body — a visible
  // flash on every AA page. The EEGO A4 combines image pages too: its driver
  // then shows base and grays itself instead of repainting a displayed base.
  const bool combinedGrayscaleBase = tiledGrayscale && (!pageHasImages || BoardConfig::isEegoA4()) &&
                                     grayscale.base == HalDisplay::GrayscaleBase::Combined;
  const bool overlapRefresh = tiledGrayscale && grayscale.asyncBase && !pageHasImages;
  auto renderGrayscalePass = [&]() {
    // A4 gray planes replace the full page, including its clipping highlights.
    if (BoardConfig::isEegoA4()) drawClippingHighlights(page, fontId, orientedMarginTop, orientedMarginLeft);
    if (absoluteImageGrayscale || needsTextGrayscale) {
      page.render(renderer, fontId, orientedMarginLeft, orientedMarginTop);
    } else {
      page.renderImages(renderer, fontId, orientedMarginLeft, orientedMarginTop);
    }
    // A4 replaces the whole frame with its gray planes, including the status bar.
    if (absoluteImageGrayscale || BoardConfig::isEegoA4()) renderStatusBar(&chapterTitle);
  };

  if (pageHasImagesNeedingDecode) {
    page.renderWithImagePlaceholders(renderer, fontId, orientedMarginLeft, orientedMarginTop);
    renderStatusBar(&chapterTitle);
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    renderer.clearScreen();
  }

  [[maybe_unused]] bool drewClippingHighlights = false;
#if FREEINK_DEVICE_PICCO && defined(SIMULATOR)
  if (cachedPixels && needsAnyGrayscale && std::getenv("CROSSPOINT_RASTER_VERIFY")) {
    auto reference = HalMemory::allocatePsram(renderer.getBufferSize());
    if (reference) {
      for (int plane = 1; plane <= 2; ++plane) {
        renderer.setRenderMode(plane == 1 ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
        renderer.beginStripTarget(reference.get(), 0, renderer.getDisplayHeight());
        renderer.clearScreen(0x00);
        renderGrayscalePass();
        renderer.endStripTarget();
        const int different =
            memcmp(reference.get(), cachedPixels + plane * renderer.getBufferSize(), renderer.getBufferSize()) != 0;
        LOG_DBG("ERS", "Page raster: verify gray plane=%d different=%d", plane, different);
      }
      renderer.setRenderMode(GfxRenderer::BW);
    }
  }
#endif

#if FREEINK_DEVICE_PICCO
  if (cachedPixels) {
    // Preserve any current status-scan ink; the cached page body starts white.
    auto* target = renderer.getFrameBuffer();
    const auto* source = cachedPixels;
#if defined(SIMULATOR)
    HalMemory::PsramBuffer reference;
    if (std::getenv("CROSSPOINT_RASTER_VERIFY")) {
      reference = HalMemory::allocatePsram(renderer.getBufferSize());
      if (reference) {
        memcpy(reference.get(), target, renderer.getBufferSize());
        renderer.beginStripTarget(reference.get(), 0, renderer.getDisplayHeight());
        drawClippingHighlights(page, fontId, orientedMarginTop, orientedMarginLeft);
        page.render(renderer, fontId, orientedMarginLeft, orientedMarginTop);
        renderer.endStripTarget();
      }
    }
#endif
    for (size_t i = 0; i < renderer.getBufferSize(); ++i) target[i] &= source[i];
#if defined(SIMULATOR)
    if (reference)
      LOG_DBG("ERS", "Page raster: verify bw different=%d",
              memcmp(reference.get(), target, renderer.getBufferSize()) != 0);
#endif
#if defined(SIMULATOR)
    LOG_DBG("ERS", "Page raster: hit page=%d", section->currentPage);
#endif
  } else
#endif
  {
    drewClippingHighlights = drawClippingHighlights(page, fontId, orientedMarginTop, orientedMarginLeft);
    page.render(renderer, fontId, orientedMarginLeft, orientedMarginTop);
  }
  renderStatusBar(&chapterTitle);
  const auto tBwRender = millis();
  if (!absoluteImageGrayscale && !BoardConfig::isEegoA4()) chapterTitle.reset();

#if FREEINK_DEVICE_PICCO && defined(SIMULATOR)
  if (lastPageTurnTime != 0) {
    LOG_DBG("ERS", "Raster study: request_to_display_start=%lums", millis() - lastPageTurnTime);
  }
#endif
  if (absoluteImageGrayscale) {
    const auto baseMode = cleanImageBasePending ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH;
    if (!renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Absolute, baseMode)) {
      LOG_ERR("ERS", "Could not start absolute image page; displaying B/W");
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
      return;
    }
    LOG_DBG("ERS", "Image page: absolute grayscale waveform");
    pagesUntilFullRefresh = 1;
  } else if (pageHasImages && !combinedGrayscaleBase) {
    // Image pages use one base refresh before the grayscale pass. FAST leaves
    // the panel receptive to the gray waveform; pending cleanup still honors
    // the scheduled/manual HALF refresh.
    renderer.displayBuffer(cleanImageBasePending ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
    pagesUntilFullRefresh = 1;
  } else if (combinedGrayscaleBase) {
    // Stash the base without activating; displayGrayBuffer() below commits
    // base + grays as one waveform.
    ReaderUtils::displayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
  } else if (needsAnyGrayscale) {
    if (pagesUntilFullRefresh <= 1) {
      // A cleanup refresh settles X3 correctly only when its grayscale
      // preconditioning waveform runs before the gray planes are written.
      renderer.displayBuffer(HalDisplay::HALF_REFRESH);
      renderer.preconditionGrayscale();
      pagesUntilFullRefresh = SETTINGS.getRefreshFrequency();
    } else if (overlapRefresh) {
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh, /*async=*/true);
    } else {
      renderer.displayGrayscaleBase(HalDisplay::FAST_REFRESH);
      pagesUntilFullRefresh--;
    }
  } else {
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  }
  const auto tDisplay = millis();

#if FREEINK_DEVICE_PICCO
  if (cachedPixels && needsAnyGrayscale && !tiledGrayscale) {
    const size_t planeBytes = renderer.getBufferSize();
    renderer.displayGrayscaleOverlay(cachedPixels + planeBytes, cachedPixels + 2 * planeBytes);
#if defined(SIMULATOR)
    LOG_DBG("ERS", "Page raster: hit full-plane render=%lums", millis() - t0);
#endif
  } else if (cachedPixels && tiledGrayscale) {
    constexpr size_t kPlaneBytes = 48000;
    renderer.waitRefreshComplete();
    renderer.writeGrayscalePlaneStrip(true, cachedPixels + kPlaneBytes, 0, renderer.getDisplayHeight());
    renderer.writeGrayscalePlaneStrip(false, cachedPixels + 2 * kPlaneBytes, 0, renderer.getDisplayHeight());
    renderer.displayGrayBuffer();
    renderer.cleanupGrayscaleWithFrameBuffer();
#if defined(SIMULATOR)
    LOG_DBG("ERS", "Page raster: hit render=%lums", millis() - t0);
#endif
  } else
#endif
      if (tiledGrayscale) {
    constexpr int STRIP_ROWS = 80;
    const int gh = renderer.getDisplayHeight();
    const int gwBytes = renderer.getDisplayWidthBytes();
    const size_t planeBytes = static_cast<size_t>(gwBytes) * gh;

#ifdef BOARD_HAS_PSRAM
    if (!grayPlanes || grayPlaneCapacity < planeBytes) {
      grayPlanes.reset();
      grayPlaneCapacity = 0;
      grayPlanes = HalMemory::allocatePsram(2 * planeBytes);
      if (grayPlanes) grayPlaneCapacity = planeBytes;
    }
#endif
    auto renderPlaneToBuffer = [&](const bool lsbPlane, uint8_t* buf) {
      renderer.setRenderMode(lsbPlane ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
      // Render an already allocated whole plane at once. Image pixel writers
      // use 16-bit offsets, so retain bands for planes larger than 64 KiB.
      const int rowsPerRender =
          planeBytes <= static_cast<size_t>(std::numeric_limits<uint16_t>::max()) + 1 ? gh : STRIP_ROWS;
      for (int y = 0; y < gh; y += rowsPerRender) {
        const int rows = std::min(gh - y, rowsPerRender);
        renderer.beginStripTarget(buf + static_cast<size_t>(y) * gwBytes, y, rows);
        renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
        renderGrayscalePass();
        renderer.endStripTarget();
      }
    };

    constexpr size_t PLANE_BUF_HEADROOM = 60000;
    constexpr size_t PLANE_BUF_MAX_ALLOC_RESERVE = 16 * 1024;
    const auto planeBufFits = [planeBytes] {
      return ESP.getFreeHeap() >= planeBytes + PLANE_BUF_HEADROOM &&
             ESP.getMaxAllocHeap() >= planeBytes + PLANE_BUF_MAX_ALLOC_RESERVE;
    };
    uint8_t* lsbPlaneBuf = nullptr;
    uint8_t* msbPlaneBuf = nullptr;
#ifdef BOARD_HAS_PSRAM
    if (grayPlanes) {
      lsbPlaneBuf = grayPlanes.get();
      msbPlaneBuf = grayPlanes.get() + planeBytes;
    }
#endif
    auto internalLsb =
        (!lsbPlaneBuf && overlapRefresh && planeBufFits()) ? makeUniqueNoThrow<uint8_t[]>(planeBytes) : nullptr;
    auto internalMsb = (internalLsb && planeBufFits()) ? makeUniqueNoThrow<uint8_t[]>(planeBytes) : nullptr;
    if (internalLsb) {
      lsbPlaneBuf = internalLsb.get();
      msbPlaneBuf = internalMsb.get();
    }

    if (lsbPlaneBuf) {
#ifdef BOARD_HAS_PSRAM
      // Images and EEGO A4 clipping highlights need separate plane passes.
      if (grayPlanes && !page.hasImages() && (!drewClippingHighlights || !BoardConfig::isEegoA4())) {
        renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
        renderer.beginGrayPairTarget(lsbPlaneBuf, msbPlaneBuf, gh);
        renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
        renderGrayscalePass();
        renderer.endStripTarget();
      } else
#endif
      {
        renderPlaneToBuffer(true, lsbPlaneBuf);
        if (msbPlaneBuf) renderPlaneToBuffer(false, msbPlaneBuf);
      }
      const auto tGrayRender = millis();

      renderer.waitRefreshComplete();
      const auto tWait = millis();

      renderer.writeGrayscalePlaneStrip(true, lsbPlaneBuf, 0, gh);
      if (msbPlaneBuf) {
        renderer.writeGrayscalePlaneStrip(false, msbPlaneBuf, 0, gh);
      } else {
        renderPlaneToBuffer(false, lsbPlaneBuf);
        renderer.writeGrayscalePlaneStrip(false, lsbPlaneBuf, 0, gh);
      }
      const auto tGrayWrite = millis();

      renderer.displayGrayBuffer();
      renderer.setRenderMode(GfxRenderer::BW);
      const auto tGrayDisplay = millis();

      renderer.cleanupGrayscaleWithFrameBuffer();
      const auto tEnd = millis();

      LOG_DBG("ERS",
              "Page render (tiled async): prewarm=%lums bw_render=%lums display=%lums gray_render=%lums "
              "wait=%lums gray_write=%lums gray_display=%lums cleanup=%lums total=%lums (planes buffered: %d)",
              tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tGrayRender - tDisplay, tWait - tGrayRender,
              tGrayWrite - tWait, tGrayDisplay - tGrayWrite, tEnd - tGrayDisplay, tEnd - t0, msbPlaneBuf ? 2 : 1);
    } else {
      auto scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(gwBytes) * STRIP_ROWS);
      renderer.waitRefreshComplete();
      if (!scratch) {
        LOG_ERR("ERS", "OOM: grayscale strip scratch (%d bytes); skipping AA this page", gwBytes * STRIP_ROWS);
        if (overlapRefresh || combinedGrayscaleBase) {
          // The BW refresh ran the shadow-free async path, so controller RAM's
          // differential baseline was never rebuilt. Even with AA skipped it must
          // be re-synced from the intact BW framebuffer, or the next differential
          // update diffs against stale contents. On the combined-base path the
          // base activation is still deferred; this cleanup commits it so the
          // page reaches the panel even without its grays.
          renderer.cleanupGrayscaleWithFrameBuffer();
        }
        if (absoluteImageGrayscale) {
          // The absolute base may not have shown the page; cancel it and show B/W.
          renderer.setRenderMode(GfxRenderer::BW);
          ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
        }
      } else {
        renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
        for (int y = 0; y < gh; y += STRIP_ROWS) {
          const int rows = (gh - y < STRIP_ROWS) ? (gh - y) : STRIP_ROWS;
          renderer.beginStripTarget(scratch.get(), y, rows);
          renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
          renderGrayscalePass();
          renderer.endStripTarget();
          renderer.writeGrayscalePlaneStrip(true, scratch.get(), y, rows);
        }
        const auto tGrayLsb = millis();

        renderer.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
        for (int y = 0; y < gh; y += STRIP_ROWS) {
          const int rows = (gh - y < STRIP_ROWS) ? (gh - y) : STRIP_ROWS;
          renderer.beginStripTarget(scratch.get(), y, rows);
          renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
          renderGrayscalePass();
          renderer.endStripTarget();
          renderer.writeGrayscalePlaneStrip(false, scratch.get(), y, rows);
        }
        const auto tGrayMsb = millis();

        renderer.displayGrayBuffer();
        renderer.setRenderMode(GfxRenderer::BW);
        const auto tGrayDisplay = millis();

        renderer.cleanupGrayscaleWithFrameBuffer();
        const auto tCleanup = millis();

        const auto tEnd = millis();
        LOG_DBG("ERS",
                "Page render (tiled): prewarm=%lums bw_render=%lums display=%lums gray_lsb=%lums "
                "gray_msb=%lums gray_display=%lums cleanup=%lums total=%lums",
                tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tGrayLsb - tDisplay, tGrayMsb - tGrayLsb,
                tGrayDisplay - tGrayMsb, tCleanup - tGrayDisplay, tEnd - t0);
      }
    }
  } else {
    if (needsAnyGrayscale) {
      if (!renderer.storeBwBuffer()) {
        LOG_ERR("ERS", "Failed to store BW buffer for grayscale render; skipping grayscale this page");
        if (absoluteImageGrayscale) {
          renderer.setRenderMode(GfxRenderer::BW);
          ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
        }
        return;
      }
      const auto tBwStore = millis();

      renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
      renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
      renderGrayscalePass();
      renderer.copyGrayscaleLsbBuffers();
      const auto tGrayLsb = millis();

      renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
      renderer.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
      renderGrayscalePass();
      renderer.copyGrayscaleMsbBuffers();
      const auto tGrayMsb = millis();

      renderer.displayGrayBuffer();
      const auto tGrayDisplay = millis();
      renderer.setRenderMode(GfxRenderer::BW);
      renderer.restoreBwBuffer();
      const auto tBwRestore = millis();

      const auto tEnd = millis();
      LOG_DBG("ERS",
              "Page render: prewarm=%lums bw_render=%lums display=%lums bw_store=%lums "
              "gray_lsb=%lums gray_msb=%lums gray_display=%lums bw_restore=%lums total=%lums",
              tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tBwStore - tDisplay, tGrayLsb - tBwStore,
              tGrayMsb - tGrayLsb, tGrayDisplay - tGrayMsb, tBwRestore - tGrayDisplay, tEnd - t0);
    } else {
      const auto tEnd = millis();
      LOG_DBG("ERS", "Page render: prewarm=%lums bw_render=%lums display=%lums total=%lums", tPrewarm - t0,
              tBwRender - tPrewarm, tDisplay - tBwRender, tEnd - t0);
    }
  }
}

int EpubReaderActivity::clippingAtPoint(const Page& page, const int x, const int y) const {
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int fontId = textSettings().getReaderFontId();
  // Legacy page ordinals have no CSS generation. Never use them to select
  // or delete a clipping in a generation-bound layout.
  const uint32_t signature = 0;
  uint16_t wordIndex = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      if (!clippingText::hasVisibleText(text)) continue;
      const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      const int width = renderer.getTextAdvanceX(clippingWordFont(renderer, fontId, *block, i), block->laidOutWord(i),
                                                 style, block->getBlockStyle().characterSpacing);
      if (width <= 0) continue;
      const uint16_t index = wordIndex++;
      const Rect rect = clippingWordRect(renderer, fontId, line, i, top + textSettings().screenMargin,
                                         left + textSettings().screenMargin, width);
      if (x < rect.x || x >= rect.x + rect.width || y < rect.y || y >= rect.y + rect.height) continue;
      const auto range = block->wordSourceRange(i);
      for (size_t j = 0; j < CLIPPINGS.clippingCount(); ++j) {
        if (clippingContainsWord(*CLIPPINGS.clippingAt(j), currentSpineIndex, section->currentPage, section->pageCount,
                                 signature, index, range.start, range.end))
          return static_cast<int>(j);
      }
    }
  }
  return -1;
}

bool EpubReaderActivity::drawClippingHighlights(const Page& page, const int fontId, const int orientedMarginTop,
                                                const int orientedMarginLeft) const {
  if (!section || !CLIPPINGS.hasClippings() || section->currentPage < 0 || section->currentPage >= section->pageCount) {
    return false;
  }

  size_t chapterClippings = 0;
  for (size_t i = 0; i < CLIPPINGS.clippingCount(); ++i) {
    if (CLIPPINGS.clippingAt(i)->spineIndex == currentSpineIndex) ++chapterClippings;
  }
  if (!chapterClippings) return false;

  const auto started = millis();
  size_t highlightedWords = 0;
  const uint16_t currentPage = static_cast<uint16_t>(section->currentPage);
  // The legacy 32-bit signature omitted CSS identity. Zero disallows its
  // ordinal fallback while source-anchored highlights continue to work.
  const uint32_t layoutSignature = 0;
  // Only legacy page-local clippings depend on the ordinal of every
  // positive-width word. Offset-anchored clippings can reject words before
  // asking the renderer for their width.
  bool needsWordOrdinals = false;
  for (size_t i = 0; i < CLIPPINGS.clippingCount(); ++i) {
    const Clipping& clipping = *CLIPPINGS.clippingAt(i);
    if (clipping.spineIndex == currentSpineIndex &&
        (clipping.startOffset == UINT32_MAX || clipping.endOffset == UINT32_MAX) &&
        clippingStoredRangeMatchesLayout(clipping, section->pageCount, layoutSignature) &&
        currentPage >= clipping.startPage && currentPage <= clipping.endPage) {
      needsWordOrdinals = true;
      break;
    }
  }
  const auto isHighlighted = [&](const uint16_t wordIndex, const TextBlock::SourceRange range) {
    // ponytail: scan at most 256 C3 / 1024 S3 clippings per word; index by chapter if this becomes slow.
    for (size_t index = 0; index < CLIPPINGS.clippingCount(); ++index) {
      const Clipping& clipping = *CLIPPINGS.clippingAt(index);
      if (clippingContainsWord(clipping, static_cast<uint16_t>(currentSpineIndex), currentPage, section->pageCount,
                               layoutSignature, wordIndex, range.start, range.end))
        return true;
    }
    return false;
  };

  const auto fillHighlight = [&](const int x, const int y, const int width, const int height) {
    if (BoardConfig::isEegoA4() && renderer.getRenderMode() != GfxRenderer::BW) {
      // Gray planes start at zero and use set bits for ink, opposite to B/W.
      // MSB plane only: light gray.
      if (renderer.getRenderMode() != GfxRenderer::GRAYSCALE_MSB) return;
      for (int py = y + (y & 1); py < y + height; py += 2) {
        for (int px = x + (x & 1); px < x + width; px += 2) renderer.drawPixel(px, py, false);
      }
    } else {
      renderer.fillRectDither(x, y, width, height, Color::LightGray);
    }
  };

  uint16_t pageWordIndex = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    bool hasPreviousHighlight = false;
    int previousHighlightX = 0;
    int previousHighlightWidth = 0;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      if (!clippingText::hasVisibleText(text)) continue;
      const auto range = block->wordSourceRange(i);
      const bool anchoredHighlight = !needsWordOrdinals && isHighlighted(0, range);
      // If a prior word is highlighted, measure this word even when it is
      // not: a zero-width word must not break the highlight's connecting gap.
      if (!needsWordOrdinals && !anchoredHighlight && !hasPreviousHighlight) continue;
      const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      int width = renderer.getTextAdvanceX(clippingWordFont(renderer, fontId, *block, i), block->laidOutWord(i), style,
                                           block->getBlockStyle().characterSpacing);
      if (width <= 0) continue;
      const uint16_t wordIndex = pageWordIndex++;
      if (!(needsWordOrdinals ? isHighlighted(wordIndex, range) : anchoredHighlight)) {
        hasPreviousHighlight = false;
        continue;
      }

      const Rect rect = clippingWordRect(renderer, fontId, line, i, orientedMarginTop, orientedMarginLeft, width);
      const int x = rect.x;
      const int y = rect.y;
      width = rect.width;
      if (width > 0) {
        const int highlightRight = x + width;
        const int previousHighlightRight = previousHighlightX + previousHighlightWidth;
        if (hasPreviousHighlight && previousHighlightRight < x) {
          fillHighlight(previousHighlightRight, y, x - previousHighlightRight, renderer.getLineHeight(fontId));
        } else if (hasPreviousHighlight && highlightRight < previousHighlightX) {
          fillHighlight(highlightRight, y, previousHighlightX - highlightRight, renderer.getLineHeight(fontId));
        }
        fillHighlight(x, y, width, renderer.getLineHeight(fontId));
        previousHighlightX = x;
        previousHighlightWidth = width;
        hasPreviousHighlight = true;
        ++highlightedWords;
      } else {
        hasPreviousHighlight = false;
      }
    }
  }
  LOG_DBG("CLIP", "Highlight pass: chapter_clips=%u highlighted_words=%u time=%lums",
          static_cast<unsigned>(chapterClippings), static_cast<unsigned>(highlightedWords), millis() - started);
  return highlightedWords != 0;
}

void EpubReaderActivity::renderStatusBar(std::optional<std::string>* chapterTitle) const {
  const int currentPage = section ? section->currentPage + 1 : 1;
  const float pageCount = section ? section->estimatedTotalPages() : 1;
  const float sectionChapterProg = (pageCount > 0) ? (static_cast<float>(currentPage) / pageCount) : 0;
  const float bookProgress = !epub     ? 0
                             : section ? static_cast<float>(pageEndPercent())
                                       : epub->calculateProgress(currentSpineIndex, sectionChapterProg) * 100;

  std::string title;
  const std::string* titleToDraw = &title;
  int textYOffset = 0;
  const auto sb = SETTINGS.statusBarSpec();

  const auto note = linkNoteTitle.draw(sb.showsTitle(), bleturner::linkNote());
  if (note == bleturner::LinkNote::Connected) {
    const auto peer = bleturner::linked();
    char connected[64];
    snprintf(connected, sizeof(connected), tr(STR_BT_CONNECTED_TO), peer.name[0] != '\0' ? peer.name : peer.addr);
    title = connected;
  } else if (note == bleturner::LinkNote::LowMemory) {
    title = tr(STR_BT_LOW_MEMORY);
  } else if (note != bleturner::LinkNote::None) {
    title = note == bleturner::LinkNote::Connecting ? tr(STR_BT_CONNECTING) : tr(STR_BT_FAILED);
  } else if (automaticPageTurnActive) {
    title = tr(STR_AUTO_TURN_ENABLED) + std::to_string(60 * 1000 / pageTurnDuration);
    const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
    if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
      textYOffset += UITheme::getInstance().getMetrics().statusBarVerticalMargin;
    }
  } else if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::CHAPTER_TITLE) {
    if (chapterTitle && chapterTitle->has_value()) {
      titleToDraw = &chapterTitle->value();
    } else {
      title = tr(STR_UNNAMED);
      if (epub) {
        const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
        if (tocIndex != -1) {
          title = epub->getTocTitle(tocIndex);
          // Empty may mean a failed SD read. Keep retained heap bounded for
          // long titles while this page's grayscale buffers are allocated.
          constexpr size_t MAX_PAGE_TITLE_CAPACITY = 128;
          if (chapterTitle && !title.empty() && title.capacity() <= MAX_PAGE_TITLE_CAPACITY) {
            chapterTitle->emplace(std::move(title));
            titleToDraw = &chapterTitle->value();
          }
        }
      }
    }
  } else if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE) {
    title = epub ? epub->getTitle() : "";
  }

  GUI.drawStatusBar(renderer, bookProgress, currentPage, pageCount, *titleToDraw, 0, textYOffset, true,
                    currentPageBookmarked, section ? section->isBuilding() : false);
}

// ---------------------------------------------------------------------------
// Toolbar reader menu
// ---------------------------------------------------------------------------

namespace {
enum class TextRow {
  Scope,
  Font,
  Size,
  LineSpacing,
  Alignment,
  Focus,
  WordSpacing,
  CharacterSpacing,
  ExtraSpacing,
  Indentation,
  Margin,
  Hyphenation,
  EmbeddedStyle,
  AntiAliasing,
  Count
};
constexpr StrId kTextRowNames[] = {StrId::STR_TEXT_SETTINGS_SCOPE, StrId::STR_FONT,
                                   StrId::STR_FONT_SIZE,           StrId::STR_LINE_SPACING,
                                   StrId::STR_PARA_ALIGNMENT,      StrId::STR_FOCUS_READING,
                                   StrId::STR_WORD_SPACING,        StrId::STR_CHARACTER_SPACING,
                                   StrId::STR_EXTRA_SPACING,       StrId::STR_PARAGRAPH_INDENTATION,
                                   StrId::STR_SCREEN_MARGIN,       StrId::STR_HYPHENATION,
                                   StrId::STR_EMBEDDED_STYLE,      StrId::STR_TEXT_AA};
constexpr StrId kCharacterSpacingIds[] = {StrId::STR_SPACING_MINUS_2, StrId::STR_SPACING_MINUS_1,
                                          StrId::STR_SPACING_ZERO, StrId::STR_SPACING_PLUS_1,
                                          StrId::STR_SPACING_PLUS_2};
constexpr StrId kAlignIds[] = {StrId::STR_JUSTIFY,     StrId::STR_ALIGN_LEFT,   StrId::STR_CENTER,
                               StrId::STR_ALIGN_RIGHT, StrId::STR_BOOK_S_STYLE, StrId::STR_JUSTIFY_BALANCED};
constexpr int kTextRowCount = static_cast<int>(std::size(kTextRowNames));
static_assert(kTextRowCount == static_cast<int>(TextRow::Count));
static_assert(std::size(kAlignIds) == CrossPointSettings::PARAGRAPH_ALIGNMENT_COUNT, "alignment labels");
}  // namespace

bool EpubReaderActivity::usesToolbarMenu() const {
  // Both board classes drive the same chrome: touch through the FreeInkUI tap
  // targets, buttons through the focused-tool pill and the panel cursor.
  return BoardConfig::isPicco() || SETTINGS.readerMenuStyle == CrossPointSettings::READER_MENU_TOOLBAR;
}

std::string EpubReaderActivity::currentChapterTitle() const {
  if (!epub) return "";
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex != -1) {
    return epub->getTocTitle(tocIndex);
  }
  return tr(STR_UNNAMED);
}

int EpubReaderActivity::textRowOffset() const { return mappedInput.hasTouch() ? 1 : 0; }

std::string EpubReaderActivity::textRowName(int row) const {
  row += textRowOffset();
  return row >= 0 && row < kTextRowCount ? I18N.get(kTextRowNames[row]) : "";
}

std::string EpubReaderActivity::textRowValue(int row) const {
  static constexpr StrId kFamily[] = {StrId::STR_NOTO_SANS};
  switch (static_cast<TextRow>(row + textRowOffset())) {
    case TextRow::Scope:
      return bookText.enabled ? tr(STR_TEXT_SETTINGS_THIS_BOOK) : tr(STR_TEXT_SETTINGS_GLOBAL);
    case TextRow::Font:
      if (textSettings().sdFontFamilyName[0] != '\0') return textSettings().sdFontFamilyName;
      return I18N.get(kFamily[textSettings().fontFamily % CrossPointSettings::FONT_FAMILY_COUNT]);
    case TextRow::Size:
      return std::to_string(textSettings().fontPointSize) + " pt";
    case TextRow::LineSpacing:
      return I18N.get(LINE_SPACING_IDS[textSettings().lineSpacing % CrossPointSettings::LINE_COMPRESSION_COUNT]);
    case TextRow::Alignment:
      return I18N.get(kAlignIds[textSettings().paragraphAlignment % CrossPointSettings::PARAGRAPH_ALIGNMENT_COUNT]);
    case TextRow::WordSpacing:
      return std::to_string(textSettings().wordSpacing) + "%";
    case TextRow::CharacterSpacing:
      return I18N.get(
          kCharacterSpacingIds[std::min<size_t>(textSettings().characterSpacing, std::size(kCharacterSpacingIds) - 1)]);
    case TextRow::Indentation:
      return textSettings().paragraphIndentSpaces ? std::to_string(textSettings().paragraphIndentSpaces)
                                                  : tr(STR_STATE_OFF);
    case TextRow::Margin:
      return std::to_string(textSettings().screenMargin);
    default:
      return "";
  }
}

// Live apply: persist, re-paginate, and let renderBook() redraw the page with
// the open panel back on top -- the book itself is the preview.
const ReaderTextSettings& EpubReaderActivity::textSettings() const {
  return bookText.enabled ? bookText.values : static_cast<const ReaderTextSettings&>(SETTINGS);
}

ReaderRenderSpec EpubReaderActivity::readerTextRenderSpec(const uint16_t width, const uint16_t height) const {
  return textSettings().readerRenderSpec(width, height, SETTINGS.imageRendering);
}

void EpubReaderActivity::showTextSaveFailure() {
  const char* options[] = {tr(STR_OK_BUTTON)};
  loadFailurePopup.showMessage("", tr(STR_TEXT_SETTINGS_SAVE_FAILED), options, 1, 0, [](int) {});
}

void EpubReaderActivity::toggleBookTextScope() {
  RenderLock lock;
  releaseSectionForChild();
  discardOverlayPage();
  auto updated = bookText;
  updated.enabled = !bookText.enabled;
  if (!updated.saved) updated.values = SETTINGS;
  if (!bookTextAvailable || !updated.save(epub->getCachePath())) {
    showTextSaveFailure();
  } else {
    updated.saved = true;
    bookText = updated;
    if (bookText.enabled) {
      sdFontSystem.ensureLoaded(renderer, bookText.values);
    } else {
      sdFontSystem.ensureLoaded(renderer);
    }
  }
  requestUpdate();
}

void EpubReaderActivity::applyTextSettingLive(ReaderTextSettings updated) {
  RenderLock lock;
  // Free pagination buffers before a possible font load and preserve the source position.
  releaseSectionForChild();
  discardOverlayPage();
  sdFontSystem.ensureLoaded(renderer, updated, bookText.enabled);
  if (bookText.enabled) {
    auto profile = bookText;
    profile.values = updated;
    if (profile.save(epub->getCachePath())) {
      bookText = profile;
    } else {
      sdFontSystem.ensureLoaded(renderer, bookText.values);
      showTextSaveFailure();
    }
  } else {
    auto& defaults = static_cast<ReaderTextSettings&>(SETTINGS);
    const auto previous = defaults;
    defaults = updated;
    if (!SETTINGS.saveToFile()) {
      defaults = previous;
      sdFontSystem.ensureLoaded(renderer);
      showTextSaveFailure();
    }
  }
  requestUpdate();
}

// Settings-style option pickers for the Text panel's enum rows. Every
// selection applies immediately to the page under the sheet.
void EpubReaderActivity::showTextRowPopup(const int row) {
  RenderLock lock;
  switch (static_cast<TextRow>(row)) {
    case TextRow::Size: {
      // The point sizes the active family actually ships.
      const auto sizes = readerFontPointSizes(&sdFontSystem.registry(), textSettings().sdFontFamilyName);
      if (sizes.empty()) return;
      std::vector<std::string> labels;
      labels.reserve(sizes.size());
      for (const uint8_t size : sizes) labels.push_back(std::to_string(size) + " pt");
      const uint8_t cur = snapToNearestPointSize(sizes, textSettings().fontPointSize);
      int curIdx = 0;
      for (size_t i = 0; i < sizes.size(); ++i) {
        if (sizes[i] == cur) curIdx = static_cast<int>(i);
      }
      overlayPopup.show(StrId::STR_FONT_SIZE, labels, curIdx, [this, sizes](int idx) {
        if (idx < 0 || idx >= static_cast<int>(sizes.size())) return;
        auto updated = textSettings();
        updated.fontPointSize = sizes[idx];
        applyTextSettingLive(updated);
      });
      break;
    }
    case TextRow::LineSpacing:
      overlayPopup.show(StrId::STR_LINE_SPACING, LINE_SPACING_IDS, static_cast<int>(std::size(LINE_SPACING_IDS)),
                        textSettings().lineSpacing % CrossPointSettings::LINE_COMPRESSION_COUNT, [this](int idx) {
                          auto updated = textSettings();
                          updated.lineSpacing = static_cast<uint8_t>(idx);
                          applyTextSettingLive(updated);
                        });
      break;
    case TextRow::Alignment:
      overlayPopup.show(StrId::STR_PARA_ALIGNMENT, kAlignIds, static_cast<int>(std::size(kAlignIds)),
                        textSettings().paragraphAlignment % CrossPointSettings::PARAGRAPH_ALIGNMENT_COUNT,
                        [this](int idx) {
                          auto updated = textSettings();
                          updated.paragraphAlignment = static_cast<uint8_t>(idx);
                          applyTextSettingLive(updated);
                        });
      break;
    case TextRow::WordSpacing: {
      constexpr int min = CrossPointSettings::WORD_SPACING_MIN;
      constexpr int max = CrossPointSettings::WORD_SPACING_MAX;
      constexpr int step = CrossPointSettings::WORD_SPACING_STEP;
      std::vector<std::string> labels;
      labels.reserve((max - min) / step + 1);
      for (int value = min; value <= max; value += step) labels.push_back(std::to_string(value) + "%");
      const int current = (std::clamp<int>(textSettings().wordSpacing, min, max) - min) / step;
      overlayPopup.show(StrId::STR_WORD_SPACING, labels, current, [this](int idx) {
        auto updated = textSettings();
        updated.wordSpacing =
            static_cast<uint8_t>(CrossPointSettings::WORD_SPACING_MIN + idx * CrossPointSettings::WORD_SPACING_STEP);
        applyTextSettingLive(updated);
      });
      break;
    }
    case TextRow::CharacterSpacing:
      overlayPopup.show(StrId::STR_CHARACTER_SPACING, kCharacterSpacingIds,
                        static_cast<int>(std::size(kCharacterSpacingIds)), textSettings().characterSpacing,
                        [this](int idx) {
                          auto updated = textSettings();
                          updated.characterSpacing = static_cast<uint8_t>(idx);
                          applyTextSettingLive(updated);
                        });
      break;
    case TextRow::Indentation: {
      std::vector<std::string> labels{tr(STR_STATE_OFF)};
      labels.reserve(6);
      for (int value = 1; value <= 5; ++value) labels.push_back(std::to_string(value));
      overlayPopup.show(StrId::STR_PARAGRAPH_INDENTATION, labels,
                        std::min<int>(textSettings().paragraphIndentSpaces, 5), [this](int idx) {
                          auto updated = textSettings();
                          updated.paragraphIndentSpaces = static_cast<uint8_t>(idx);
                          applyTextSettingLive(updated);
                        });
      break;
    }
    case TextRow::Margin: {
      constexpr int min = CrossPointSettings::SCREEN_MARGIN_MIN;
      constexpr int max = CrossPointSettings::SCREEN_MARGIN_MAX;
      constexpr int step = CrossPointSettings::SCREEN_MARGIN_STEP;
      std::vector<std::string> labels;
      labels.reserve((max - min) / step + 1);
      for (int value = min; value <= max; value += step) labels.push_back(std::to_string(value));
      const int current = (std::clamp<int>(textSettings().screenMargin, min, max) - min) / step;
      overlayPopup.show(StrId::STR_SCREEN_MARGIN, labels, current, [this](int idx) {
        auto updated = textSettings();
        updated.screenMargin =
            static_cast<uint8_t>(CrossPointSettings::SCREEN_MARGIN_MIN + idx * CrossPointSettings::SCREEN_MARGIN_STEP);
        applyTextSettingLive(updated);
      });
      break;
    }
    default:
      return;
  }
  lock.unlock();
  paintOverlayPopup();
}

void EpubReaderActivity::discardOverlayPage() {
  if (!overlayPageStored) return;
  renderer.discardStoredBwBuffer();
  overlayPageStored = false;
}

// Push freshly painted overlay chrome. Where the panel supports it the refresh
// is fired deferred: the loop keeps polling input while the waveform runs, so
// the chrome answers taps and buttons the moment it is visible instead of only
// after a blocking displayBuffer() returns. Caller must hold the RenderLock.
void EpubReaderActivity::pushOverlayRefresh() {
  if (renderer.supportsAsyncRefresh()) {
    renderer.displayBufferAsync(HalDisplay::FAST_REFRESH);
    overlayRefreshPending = true;
  } else {
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }
}

// Wait out a pending deferred overlay refresh and reseed the panel's
// differential baseline from the framebuffer: the shadow-free async path skips
// the post-refresh resync, so without this the next FAST diff would run
// against the frame from before the chrome and leave stale pixels on the
// glass. Caller must hold the RenderLock.
void EpubReaderActivity::settleOverlayRefresh() {
  if (!overlayRefreshPending) return;
  overlayRefreshPending = false;
  renderer.cleanupGrayscaleWithFrameBuffer();  // waits, then reseeds the baseline
}

void EpubReaderActivity::openOverlay(Overlay target) {
  mappedInput.resetHomeButtonInput();
  RenderLock lock;
  const Overlay previous = overlay;
  const uint32_t paintsBefore = overlayPaintsAfterRender.load();
  if (!toolbarUi) toolbarUi = std::make_unique<ReaderToolbarUi>(renderer);
  if (previous == Overlay::None) toolbarUi->begin();
  // Buttons show a cursor from the start; touch boards only once a button moves it.
  panelCursorShown = !mappedInput.hasTouch();
  switch (target) {
    case Overlay::Toolbar:
      focusedTool = 0;
      break;
    case Overlay::Contents: {
      panelIndex = std::max(0, currentTocIndex());
      // Fresh viewport opening on the current chapter, cursor shown or not.
      toolbarUi->nav().reset(panelIndex);
      toolbarUi->nav().top = panelIndex;
      break;
    }
    case Overlay::Text:
      panelIndex = 0;
      toolbarUi->nav().reset();
      break;
    case Overlay::FontFamily: {
      const auto& registry = sdFontSystem.registry();
      const auto* family = registry.findFamily(textSettings().sdFontFamilyName);
      panelIndex = family ? static_cast<int>(family - registry.getFamilies().data()) + 1 : 0;
      toolbarUi->nav().reset(panelIndex);
      toolbarUi->nav().top = panelIndex;
      break;
    }
    case Overlay::More:
      panelIndex = 0;
      buildMoreActions();
      toolbarUi->nav().reset();
      break;
    default:
      break;
  }
  panelHoldJumped = false;
  // Publish the overlay only now that its state is set up: the render task
  // paints it as soon as it sees it open, and the early return below trusts
  // that paint.
  overlay = target;

  // The page is already on screen and still in the framebuffer, so paint the
  // chrome straight onto it and push one refresh. requestUpdate() would
  // re-render the whole page first: slow, and visibly wrong, since that repaint
  // lands before the overlay does.
  //
  // Refresh mode: FAST for every overlay paint, first open included. The AA
  // pass only grays glyph edges, and residue a FAST differential leaves under
  // the sheet has not shown in practice; it also self-heals on the
  // Xteink-class panels, whose close path re-renders the page. If text or
  // images ever visibly ghost through the chrome, restore a HALF cleanup on
  // the first open (see #2190 for the mechanism).
  if (section && !pageBufferStale) {
    // Serialize against the render task: renderBook may be mid-page (status
    // bar included) in the shared framebuffer, and painting the chrome from
    // the loop task at the same time interleaves the two frames.
    settleOverlayRefresh();
    if (previous == Overlay::None && overlayPaintsAfterRender.load() != paintsBefore) {
      // A page render was in flight: renderBook() finished it while this waited
      // for the lock, saw the overlay open, snapshotted the clean page and
      // painted the chrome. Doing it again here would snapshot the page with
      // the chrome on it and push a second refresh.
      return;
    }
    if (previous == Overlay::None) {
      // Snapshot the clean page so stepping back from a panel to the toolbar
      // (and closing, where supported) can restore it without a re-render.
      overlayPageStored = renderer.storeBwBuffer();
    } else if (overlayPageStored) {
      // Overlay -> overlay: wipe the previous chrome (toolbar header, sheet,
      // progress row) back to the clean page so none of it shows around or
      // through the new sheet; re-store for the next transition. No baseline
      // resync: the glass still shows the old chrome, and the differential
      // must keep diffing against it to erase it.
      renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
      overlayPageStored = renderer.storeBwBuffer();
    }
    renderOverlay();
    pushOverlayRefresh();
  } else {
    requestUpdate();  // no page in the framebuffer: renderBook() draws the overlay once it is
  }
}

// Grayscale panels re-render to restore AA; other boards restore the B/W snapshot.
bool EpubReaderActivity::closeOverlayToPage() {
  mappedInput.resetHomeButtonInput();
  {
    RenderLock lock;
    overlay = Overlay::None;
    overlayPopup.dismiss();  // an option picker cannot outlive its panel
    toolbarUi.reset();       // ~1 KB of interaction table + props, only needed while open
    if (BoardConfig::isEegoA4()) pagesUntilFullRefresh = 1;
    if (!xteinkClassPanel() && overlayPageStored) {
      settleOverlayRefresh();
      // Keep diffing against the chrome still visible on the panel.
      renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
      overlayPageStored = false;
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      return true;
    }
    discardOverlayPage();
  }
  requestUpdate();  // redraw the clean page
  return false;
}

void EpubReaderActivity::prepareForQuickSettings() {
  if (overlay == Overlay::None) return;
  if (!closeOverlayToPage()) requestUpdateAndWait();
}

void EpubReaderActivity::openReaderMenuFromQuickSettings() { openReaderMenu(); }

void EpubReaderActivity::renderOverlay() {
  if (!epub || !section || !toolbarUi) return;

  ReaderToolbarUi::Model model;
  // The toolbar's tool pill is the button-navigation cursor: tap-first (same
  // convention as the panel lists), it only shows once a button has moved it.
  // Panels override below: there the pill marks the open panel on every board.
  model.activeTool = (overlay == Overlay::Toolbar && !panelCursorShown) ? -1 : focusedTool;
  // Strings the model points at live here until render() returns.
  std::string chapterTitle, pageInfo;

  if (overlay == Overlay::Toolbar) {
    chapterTitle = currentChapterTitle();
    const int pageCount = section->estimatedTotalPages();
    const int percent = pageEndPercent();
    pageInfo = std::to_string(section->currentPage + 1) + "/" + std::to_string(pageCount) + "   " +
               std::to_string(percent) + "%";
    model.chapterTitle = chapterTitle.c_str();
    model.pageInfo = pageInfo.c_str();
    model.progressPermille = percent * 10;
    toolbarUi->setModel(model);
    toolbarUi->render();
    return;
  }

  // Panels (Contents / Text / More): a bottom sheet over the page.
  model.panel = true;
  if (!mappedInput.hasTouch()) {
    model.denseRows = true;
  }
  // Tap-first: the cursor is only drawn once a button has moved it, so a
  // tapped row does not stay inverted after its action.
  model.selectedIndex = panelCursorShown ? panelIndex : -1;
  if (overlay == Overlay::Contents) {
    model.panelTitle = tr(STR_TOOL_CONTENTS);
    model.itemCount = epub->getTocItemsCount();
    model.rowText = [this](int i) {
      const auto item = epub->getTocItem(i);
      const int depth = item.level > 1 ? (item.level - 1) * 2 : 0;
      return std::string(depth, ' ') + item.title;
    };
  } else if (overlay == Overlay::Text) {
    model.panelTitle = tr(STR_TOOL_TEXT);
    if (mappedInput.hasTouch()) {
      model.textScopeLabel = bookText.enabled ? tr(STR_TEXT_SETTINGS_THIS_BOOK) : tr(STR_TEXT_SETTINGS_GLOBAL);
    }
    model.itemCount = kTextRowCount - textRowOffset();
    model.rowText = [this](int i) { return textRowName(i); };
    model.rowValue = [this](int i) { return textRowValue(i); };
    model.rowCheckboxContext = this;
    model.rowCheckbox = [](void* context, int i, freeink::ui::ListItem& item) {
      const auto* reader = static_cast<EpubReaderActivity*>(context);
      const auto& text = reader->textSettings();
      switch (static_cast<TextRow>(i + reader->textRowOffset())) {
        case TextRow::Focus:
          GUI.setCheckboxRow(item, text.focusReadingEnabled);
          break;
        case TextRow::ExtraSpacing:
          GUI.setCheckboxRow(item, text.extraParagraphSpacing);
          break;
        case TextRow::Hyphenation:
          GUI.setCheckboxRow(item, text.hyphenationEnabled);
          break;
        case TextRow::EmbeddedStyle:
          GUI.setCheckboxRow(item, text.embeddedStyle);
          break;
        case TextRow::AntiAliasing:
          GUI.setCheckboxRow(item, text.textAntiAliasing);
          break;
        default:
          break;
      }
    };
  } else if (overlay == Overlay::FontFamily) {
    model.panelTitle = tr(STR_FONT);
    model.itemCount = 1 + sdFontSystem.registry().getFamilyCount();
    model.rowText = [](int i) {
      if (i == 0) return std::string(tr(STR_NOTO_SANS));
      return sdFontSystem.registry().getFamilies()[i - 1].name;
    };
    model.rowValue = [this](int i) {
      const bool selected = i == 0
                                ? textSettings().sdFontFamilyName[0] == '\0'
                                : sdFontSystem.registry().getFamilies()[i - 1].name == textSettings().sdFontFamilyName;
      return selected ? std::string(tr(STR_SELECTED)) : std::string();
    };
  } else {
    model.panelTitle = tr(STR_TOOL_MORE);
    model.itemCount = static_cast<int>(moreItems.size());
    model.rowText = [this](int i) { return moreRowName(i); };
    model.rowValue = [this](int i) { return moreRowValue(i); };
    model.rowCheckboxContext = this;
    model.rowCheckbox = [](void* ctx, int i, freeink::ui::ListItem& item) {
      const auto* self = static_cast<EpubReaderActivity*>(ctx);
      using MA = EpubReaderMenuActivity::MenuAction;
      const auto action = self->moreItems[i].action;
      if (action == MA::NIGHT_MODE) GUI.setCheckboxRow(item, SETTINGS.screenInverted);
      if (action == MA::BLUETOOTH) GUI.setCheckboxRow(item, SETTINGS.ble.enabled);
      if (action == MA::FRONTLIGHT) GUI.setCheckboxRow(item, Frontlight.isOn());
    };
  }
  toolbarUi->setModel(model);
  toolbarUi->render();
}

void EpubReaderActivity::handleOverlayInput() {
  if (!toolbarUi) return;

  // A modal option picker over the panel owns all input while open.
  if (overlayPopup.isActive()) {
    OptionPopup::DeferredSelection selection;
    bool redraw = false;
    {
      RenderLock lock;
      overlayPopup.handleInputDeferred(mappedInput, [&redraw] { redraw = true; }, selection);
    }
    selection.run();
    if (redraw) {
      if (overlayPopup.isActive()) {
        paintOverlayPopup();  // highlight moved
        return;
      }
      // Dismissed or selected: erase the dialog -- clean page back, then the
      // panel over it (the dialog can overhang the sheet onto the page).
      RenderLock lock;
      settleOverlayRefresh();
      if (overlayPageStored) {
        renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
        overlayPageStored = renderer.storeBwBuffer();
        renderOverlay();
        pushOverlayRefresh();
      } else {
        requestUpdate();
      }
    }
    return;
  }
  const auto fastRedraw = [this] {
    RenderLock lock;  // the render task shares the framebuffer
    settleOverlayRefresh();
    renderOverlay();
    pushOverlayRefresh();
  };

  const auto stepChapter = [this](int direction) {
    RenderLock lock;
    const int spineCount = epub->getSpineItemsCount();
    if (spineCount == 0) return;
    // The overlay stays up and is redrawn over the new page by renderBook().
    const auto gotoSpine = [this, spineCount](int target) {
      target = std::clamp(target, 0, spineCount - 1);
      if (target != currentSpineIndex) {
        clearDeferredReposition();
        nextPageNumber = 0;
        currentSpineIndex = target;
        section.reset();
      }
      requestUpdate();
    };
    const int count = epub->getTocItemsCount();
    if (count == 0) {
      gotoSpine(currentSpineIndex + direction);
      return;
    }
    bool fallbackAnchorAhead = false;
    const int currentToc = currentTocIndex(direction > 0 ? &fallbackAnchorAhead : nullptr);
    int first = currentToc >= 0 ? currentToc + direction : (direction > 0 ? 0 : count - 1);
    if (fallbackAnchorAhead) first = currentToc;
    if (currentToc >= 0 && currentToc < count) {
      const auto currentItem = epub->getTocItem(currentToc);
      if (direction > 0 ? currentItem.spineIndex > currentSpineIndex : currentItem.spineIndex < currentSpineIndex)
        first = currentToc;
    }
    for (int index = first; index >= 0 && index < count; index += direction) {
      const auto item = epub->getTocItem(index);
      if (item.spineIndex < 0 || item.spineIndex >= spineCount) continue;
      if (currentToc < 0 &&
          (direction > 0 ? item.spineIndex < currentSpineIndex : item.spineIndex >= currentSpineIndex))
        continue;
      clearDeferredReposition();
      currentSpineIndex = item.spineIndex;
      pendingAnchor = item.anchor;
      nextPageNumber = 0;
      section.reset();
      discardOverlayPage();
      requestUpdate();
      return;
    }
    for (int index = 0; index < count; ++index) {
      const auto item = epub->getTocItem(index);
      if (item.spineIndex >= 0 && item.spineIndex < spineCount) return;
    }
    gotoSpine(currentSpineIndex + direction);
  };
  const auto toolOverlay = [](int tool) {
    return tool == 0 ? Overlay::Contents : (tool == 1 ? Overlay::Text : Overlay::More);
  };

  // Touch first: FreeInkUI routes the frame against the tap targets the last
  // render registered and hands back the action it mapped to.
  const auto routed = toolbarUi->route(mappedInput);

  // --- Toolbar ---
  if (overlay == Overlay::Toolbar) {
    switch (routed.event) {
      case ReaderToolbarUi::Event::Dismiss:
        closeOverlayToPage();
        return;
      case ReaderToolbarUi::Event::Tool:
        focusedTool = routed.value;
        openOverlay(toolOverlay(focusedTool));
        return;
      case ReaderToolbarUi::Event::PrevChapter:
        stepChapter(-1);
        return;
      case ReaderToolbarUi::Event::NextChapter:
        stepChapter(1);
        return;
      case ReaderToolbarUi::Event::Scrub:
        jumpToPercent((routed.permille + 5) / 10);
        return;
      default:
        break;
    }
    if (routed.routed) return;  // a touch frame the chrome consumed (or dead space)

    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      closeOverlayToPage();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Left)) {
      focusedTool = (focusedTool + 2) % 3;
      panelCursorShown = true;
      fastRedraw();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
      focusedTool = (focusedTool + 1) % 3;
      panelCursorShown = true;
      fastRedraw();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      openOverlay(toolOverlay(focusedTool));
      return;
    }
    const bool prev = mappedInput.wasReleased(MappedInputManager::Button::Up);
    const bool next = mappedInput.wasReleased(MappedInputManager::Button::Down);
    if (prev || next) {
      stepChapter(next ? 1 : -1);
    }
    return;
  }

  // --- Panels (Contents / Text / More) ---
  const int count = overlay == Overlay::Contents     ? epub->getTocItemsCount()
                    : overlay == Overlay::Text       ? kTextRowCount - textRowOffset()
                    : overlay == Overlay::FontFamily ? 1 + sdFontSystem.registry().getFamilyCount()
                                                     : static_cast<int>(moreItems.size());

  // Activate the highlighted row: change a value / jump to a chapter / run an
  // action. Shared by the Confirm button and a row tap.
  const auto activateRow = [this, count, &fastRedraw] {
    if (panelIndex < 0 || panelIndex >= count) return;
    if (overlay == Overlay::Text) {
      const auto row = static_cast<TextRow>(panelIndex + textRowOffset());
      if (row == TextRow::Scope) {
        toggleBookTextScope();
      } else if (row == TextRow::Font) {
        openOverlay(Overlay::FontFamily);
      } else if (row == TextRow::Focus || row == TextRow::ExtraSpacing || row == TextRow::Hyphenation ||
                 row == TextRow::EmbeddedStyle || row == TextRow::AntiAliasing) {
        auto updated = textSettings();
        switch (row) {
          case TextRow::Focus:
            updated.focusReadingEnabled = !updated.focusReadingEnabled;
            break;
          case TextRow::ExtraSpacing:
            updated.extraParagraphSpacing = !updated.extraParagraphSpacing;
            break;
          case TextRow::Hyphenation:
            updated.hyphenationEnabled = !updated.hyphenationEnabled;
            break;
          case TextRow::EmbeddedStyle:
            updated.embeddedStyle = !updated.embeddedStyle;
            break;
          case TextRow::AntiAliasing:
            updated.textAntiAliasing = !updated.textAntiAliasing;
            break;
          default:
            break;
        }
        applyTextSettingLive(updated);
      } else {
        // Enum rows open the Settings-style option picker.
        showTextRowPopup(static_cast<int>(row));
      }
    } else if (overlay == Overlay::FontFamily) {
      auto updated = textSettings();
      if (panelIndex == 0) {
        updated.fontFamily = CrossPointSettings::NOTOSANS;
        updated.sdFontFamilyName[0] = '\0';
      } else {
        const auto& name = sdFontSystem.registry().getFamilies()[panelIndex - 1].name;
        strncpy(updated.sdFontFamilyName, name.c_str(), sizeof(updated.sdFontFamilyName) - 1);
        updated.sdFontFamilyName[sizeof(updated.sdFontFamilyName) - 1] = '\0';
      }
      {
        RenderLock lock;
        overlay = Overlay::Text;
        panelIndex = static_cast<int>(TextRow::Font) - textRowOffset();
        toolbarUi->nav().reset(panelIndex);
      }
      applyTextSettingLive(updated);
    } else if (overlay == Overlay::Contents) {
      {
        RenderLock lock;
        const auto item = epub->getTocItem(panelIndex);
        if (item.spineIndex != -1) {
          clearDeferredReposition();
          currentSpineIndex = item.spineIndex;
          pendingAnchor = item.anchor;
          nextPageNumber = 0;
          section.reset();
        }
        overlay = Overlay::None;
        discardOverlayPage();
      }
      requestUpdate();
    } else if (overlay == Overlay::More) {
      activateMoreRow(panelIndex);
    }
  };

  // Steps up to the toolbar -- the Back button and a tap on the page above
  // the sheet.
  const auto dismissPanel = [this] {
    if (overlay == Overlay::FontFamily) {
      openOverlay(Overlay::Text);
      return;
    }
    {
      RenderLock lock;
      overlay = Overlay::Toolbar;
      // Restore and re-store the page before painting the toolbar again.
      if (overlayPageStored) {
        settleOverlayRefresh();
        // No baseline resync: the glass shows the panel, and erasing it needs
        // the differential to keep diffing against the last pushed frame.
        renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
        overlayPageStored = renderer.storeBwBuffer();
        renderOverlay();
        pushOverlayRefresh();
        return;
      }
    }
    requestUpdate();
  };

  // Pages the list by one screen of rows through the nav (measured page size,
  // no-op at the ends). A shown cursor rides along so the buttons continue
  // from what is visible; on touch boards only the viewport moves.
  const auto pageList = [this, count](int direction) {
    if (count <= 0) return;
    RenderLock lock;
    const int pageRows = std::max(1, toolbarUi->visibleRows());
    const bool moved = toolbarUi->nav().scrollBy(direction * pageRows, count);
    if (panelCursorShown) {
      panelIndex = std::clamp(panelIndex + direction * pageRows, 0, count - 1);
    }
    if (panelCursorShown || moved) {
      settleOverlayRefresh();
      renderOverlay();
      pushOverlayRefresh();
    }
  };

  switch (routed.event) {
    case ReaderToolbarUi::Event::Dismiss:
      dismissPanel();
      return;
    case ReaderToolbarUi::Event::Tool: {
      // Sheet-bottom tool switcher: hop straight to another panel.
      const Overlay target = toolOverlay(routed.value);
      if (target != overlay) {
        focusedTool = routed.value;
        openOverlay(target);
      }
      return;
    }
    case ReaderToolbarUi::Event::Row:
      panelIndex = routed.value;
      panelCursorShown = false;
      activateRow();
      return;
    case ReaderToolbarUi::Event::ToggleTextScope:
      toggleBookTextScope();
      return;
    case ReaderToolbarUi::Event::PrevListPage:
      pageList(-1);
      return;
    case ReaderToolbarUi::Event::NextListPage:
      pageList(1);
      return;
    default:
      break;
  }
  // Swipe up/down pages the list. Checked before the routed-frame return:
  // FUI routes every touch frame over the sheet, so a swipe's frames count as
  // routed (without dispatching -- too much travel for a tap) and the gesture
  // would otherwise never be seen.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    pageList(swipe == MappedInputManager::SwipeDir::Up ? 1 : -1);
    return;
  }
  if (routed.routed) return;  // consumed by the chrome (title band, dead space)

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    dismissPanel();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateRow();
    return;
  }

  // Up/Down (side) and Left/Right (front) move the cursor: a tap steps one
  // row, holding past PANEL_HOLD_MS jumps PANEL_HOLD_STEP rows in one go, which
  // is how you cross a hundreds-of-chapters contents list without a press per
  // row. The jump fires once on the hold and swallows the release that ends it,
  // so it never doubles up with the tap step.
  if (count > 0) {
    const bool up = mappedInput.isPressed(MappedInputManager::Button::Up) ||
                    mappedInput.isPressed(MappedInputManager::Button::Left);
    const bool down = mappedInput.isPressed(MappedInputManager::Button::Down) ||
                      mappedInput.isPressed(MappedInputManager::Button::Right);
    if (!panelHoldJumped && (up || down) && mappedInput.getHeldTime() >= PANEL_HOLD_MS) {
      const int step = down ? PANEL_HOLD_STEP : -PANEL_HOLD_STEP;
      panelIndex = std::clamp(panelIndex + step, 0, count - 1);
      panelHoldJumped = true;
      panelCursorShown = true;
      fastRedraw();
      return;
    }

    const bool releasedUp = mappedInput.wasReleased(MappedInputManager::Button::Up) ||
                            mappedInput.wasReleased(MappedInputManager::Button::Left);
    const bool releasedDown = mappedInput.wasReleased(MappedInputManager::Button::Down) ||
                              mappedInput.wasReleased(MappedInputManager::Button::Right);
    if (releasedUp || releasedDown) {
      if (!panelHoldJumped) {
        panelIndex = releasedUp ? ButtonNavigator::previousIndex(panelIndex, count)
                                : ButtonNavigator::nextIndex(panelIndex, count);
        panelCursorShown = true;
        fastRedraw();
      }
      panelHoldJumped = false;
    }
  }
}

// First paint of the option picker over the panel (and highlight repaints).
// The dialog draws over the current framebuffer without clearing; erasing it
// on dismissal is the popup gate's restore in handleOverlayInput().
void EpubReaderActivity::paintOverlayPopup() {
  RenderLock lock;
  settleOverlayRefresh();
  overlayPopup.render(renderer);
  pushOverlayRefresh();
}

// The More panel carries everything the classic list menu offers except the
// two entries that have their own tool (chapters -> Contents, text -> Text).
void EpubReaderActivity::buildMoreActions() {
  using MA = EpubReaderMenuActivity::MenuAction;
  EpubReaderMenuActivity::buildMenuItems(moreItems, !currentPageFootnotes.empty(), !cachedBookmarks.empty(),
                                         CLIPPINGS.hasClippings(), epub->getTocItemsCount() > 0,
                                         !bookSearchQuery.empty());
  moreItems.erase(std::remove_if(moreItems.begin(), moreItems.end(),
                                 [](const auto& item) {
                                   return item.action == MA::SELECT_CHAPTER || item.action == MA::TEXT_SETTINGS;
                                 }),
                  moreItems.end());
  if (footnoteDepth > 0) moreItems.insert(moreItems.begin(), {MA::RETURN_TO_POSITION, StrId::STR_RETURN_TO_POSITION});
}

std::string EpubReaderActivity::moreRowName(int row) const {
  return row >= 0 && row < static_cast<int>(moreItems.size()) ? I18N.get(moreItems[row].labelId) : "";
}

std::string EpubReaderActivity::moreRowValue(int row) const {
  using MA = EpubReaderMenuActivity::MenuAction;
  static constexpr StrId kOrient[] = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW, StrId::STR_ORIENTATION_INVERTED,
                                      StrId::STR_LANDSCAPE_CCW};
  static_assert(std::size(kOrient) == CrossPointSettings::ORIENTATION_COUNT, "orientation labels");
  if (row < 0 || row >= static_cast<int>(moreItems.size())) return "";
  switch (moreItems[row].action) {
    case MA::ROTATE_SCREEN:
      return I18N.get(kOrient[SETTINGS.orientation % CrossPointSettings::ORIENTATION_COUNT]);
    case MA::AUTO_PAGE_TURN:
      return (!automaticPageTurnActive || autoTurnOption == 0 ||
              autoTurnOption >= static_cast<int>(std::size(PAGE_TURN_RATES)))
                 ? std::string(tr(STR_STATE_OFF))
                 : std::to_string(PAGE_TURN_RATES[autoTurnOption]);
    default:
      return "";
  }
}

void EpubReaderActivity::activateMoreRow(int row) {
  using MA = EpubReaderMenuActivity::MenuAction;
  if (row < 0 || row >= static_cast<int>(moreItems.size())) return;
  {
    RenderLock lock;  // several actions launch screens that paint the framebuffer
    settleOverlayRefresh();
  }
  const auto action = moreItems[row].action;
  // In-place toggles keep the panel open and re-render the page beneath it.
  switch (action) {
    case MA::ROTATE_SCREEN: {
      static constexpr StrId kOrientIds[] = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW,
                                             StrId::STR_ORIENTATION_INVERTED, StrId::STR_LANDSCAPE_CCW};
      static_assert(std::size(kOrientIds) == CrossPointSettings::ORIENTATION_COUNT, "orientation options");
      {
        RenderLock lock;
        overlayPopup.show(StrId::STR_ORIENTATION, kOrientIds, static_cast<int>(std::size(kOrientIds)),
                          SETTINGS.orientation % CrossPointSettings::ORIENTATION_COUNT, [this](int idx) {
                            if (idx == SETTINGS.orientation) return;
                            applyOrientation(static_cast<uint8_t>(idx));
                            requestUpdate();
                          });
      }
      paintOverlayPopup();
      return;
    }
    case MA::AUTO_PAGE_TURN: {
      std::vector<std::string> labels;
      labels.reserve(std::size(PAGE_TURN_RATES));
      labels.emplace_back(tr(STR_STATE_OFF));
      for (size_t i = 1; i < std::size(PAGE_TURN_RATES); ++i) labels.push_back(std::to_string(PAGE_TURN_RATES[i]));
      {
        RenderLock lock;
        overlayPopup.show(StrId::STR_AUTO_TURN_PAGES_PER_MIN, labels, automaticPageTurnActive ? autoTurnOption : 0,
                          [this](int idx) {
                            autoTurnOption = idx;
                            toggleAutoPageTurn(static_cast<uint8_t>(idx));
                          });
      }
      paintOverlayPopup();
      return;
    }
    case MA::BLUETOOTH:
      EpubReaderMenuActivity::toggleBluetooth();
      {
        RenderLock lock;
        renderOverlay();
        pushOverlayRefresh();
      }
      return;
    case MA::NIGHT_MODE: {
      {
        RenderLock lock;
        SETTINGS.screenInverted = SETTINGS.screenInverted == 0 ? 1 : 0;
        discardOverlayPage();
      }
      SETTINGS.saveToFile();
      requestUpdate();
      return;
    }
    case MA::FRONTLIGHT: {
      const bool lightOn = !Frontlight.isOn();
      Frontlight.setOn(lightOn);
      SETTINGS.frontlightOn = lightOn ? 1 : 0;
      SETTINGS.saveToFile();
      {
        RenderLock lock;  // the render task shares the framebuffer
        renderOverlay();
        renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      }
      return;
    }
    default:
      break;
  }
  // Leaf actions open their own screen / perform the action; close the overlay first.
  {
    RenderLock lock;
    overlay = Overlay::None;
    if (action == MA::GO_TO_PERCENT && overlayPageStored) {
      // Wipe the toolbar before the percent dialog draws over the page.
      settleOverlayRefresh();
      renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
      overlayPageStored = false;
    } else {
      discardOverlayPage();
    }
  }
  if (action == MA::TOGGLE_BOOKMARK) {
    // No child activity here to trigger the re-render the list menu relies on:
    // show the same confirmation popup the long-press path does.
    addBookmark();
    showBookmarkMessage = true;
    bookmarkMessageTime = millis();
    requestUpdate();
    return;
  }
  onReaderMenuConfirm(action);
  // Child screens re-render the reader on Pop; GO_HOME/DELETE_CACHE leave the
  // reader entirely. In-place actions would otherwise leave the closed panel
  // on screen.
  if (action != MA::GO_HOME && action != MA::DELETE_CACHE) requestUpdate();
}

void EpubReaderActivity::navigateToHref(const std::string& hrefStr, const bool savePosition) {
  if (!epub) return;

  std::string anchor;
  const auto hashPos = hrefStr.find('#');
  if (hashPos != std::string::npos && hashPos + 1 < hrefStr.size()) {
    anchor = hrefStr.substr(hashPos + 1);
  }

  bool sameFile = !hrefStr.empty() && hrefStr[0] == '#';
  int targetSpineIndex = sameFile ? currentSpineIndex : epub->resolveHrefToSpineIndex(hrefStr);

  if (targetSpineIndex < 0) {
    LOG_DBG("ERS", "Could not resolve href: %s", hrefStr.c_str());
    return;
  }

  {
    RenderLock lock;
    if (savePosition) rememberLinkPosition();
    clearDeferredReposition();
    pendingAnchor = std::move(anchor);
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = 0;
    section.reset();
  }
  requestUpdate();
  LOG_DBG("ERS", "Navigated to spine %d for href: %s", targetSpineIndex, hrefStr.c_str());
}

void EpubReaderActivity::rememberLinkPosition() {
  if (footnoteDepth == MAX_FOOTNOTE_DEPTH) {
    std::copy(savedPositions + 1, savedPositions + MAX_FOOTNOTE_DEPTH, savedPositions);
    --footnoteDepth;
  }
  const int page = section ? section->currentPage : nextPageNumber;
  savedPositions[footnoteDepth++] = {currentSpineIndex, page};
  LOG_DBG("ERS", "Saved position [%d]: spine %d, page %d", footnoteDepth, currentSpineIndex, page);
}

void EpubReaderActivity::saveLinkStack() const {
  // [depth] then depth x (spine u16 LE, page u16 LE)
  uint8_t data[1 + MAX_FOOTNOTE_DEPTH * 4];
  size_t size = 0;
  data[size++] = static_cast<uint8_t>(footnoteDepth);
  for (int i = 0; i < footnoteDepth; i++) {
    const SavedPosition& pos = savedPositions[i];
    data[size++] = pos.spineIndex & 0xFF;
    data[size++] = (pos.spineIndex >> 8) & 0xFF;
    data[size++] = pos.pageNumber & 0xFF;
    data[size++] = (pos.pageNumber >> 8) & 0xFF;
  }
  HalFile f;
  if (!Storage.openFileForWrite("ERS", epub->getCachePath() + "/links.bin", f)) return;
  if (f.write(data, size) != size) LOG_ERR("ERS", "Failed to write link stack");
}

void EpubReaderActivity::loadLinkStack() {
  const std::string path = epub->getCachePath() + "/links.bin";
  if (!Storage.exists(path.c_str())) return;
  {
    HalFile f;
    uint8_t data[1 + MAX_FOOTNOTE_DEPTH * 4];
    if (Storage.openFileForRead("ERS", path, f)) {
      const int size = f.read(data, sizeof(data));
      const int depth = size > 0 ? data[0] : 0;
      if (depth >= 1 && depth <= MAX_FOOTNOTE_DEPTH && size == 1 + depth * 4) {
        const int spineCount = epub->getSpineItemsCount();
        bool valid = true;
        for (int i = 0; i < depth; i++) {
          const uint8_t* p = data + 1 + i * 4;
          savedPositions[i] = {p[0] | (p[1] << 8), p[2] | (p[3] << 8)};
          valid = valid && savedPositions[i].spineIndex < spineCount;
        }
        if (valid) {
          footnoteDepth = depth;
          LOG_DBG("ERS", "Loaded link stack, depth %d", depth);
        }
      }
    }
  }
  // Consumed once: a later exit rewrites it, and an unclean shutdown must not
  // resurrect a stale stack.
  Storage.remove(path.c_str());
}

void EpubReaderActivity::restoreSavedPosition() {
  if (footnoteDepth <= 0) return;
  footnoteDepth--;
  const auto& pos = savedPositions[footnoteDepth];
  LOG_DBG("ERS", "Restoring position [%d]: spine %d, page %d", footnoteDepth, pos.spineIndex, pos.pageNumber);

  {
    RenderLock lock;
    clearDeferredReposition();
    currentSpineIndex = pos.spineIndex;
    nextPageNumber = pos.pageNumber;
    section.reset();
  }
  requestUpdate();
}

void EpubReaderActivity::prepareForSleep() {
  ReaderActivity::prepareForSleep();
  if (!epub || !KOREADER_STORE.getSyncOnSleep() || !KOREADER_STORE.hasCredentials()) return;
  // Sync On Sleep runs after this activity is gone, so hand over the position now.
  // ActivityManager already holds the render lock here; taking it again would deadlock.
  CrossPointPosition position = getCurrentPosition();
  if (isAtEndOfBook() && epub->getSpineItemsCount() > 0) {
    // The finished screen sits one past the last chapter, which has no size or XPath.
    // Hand over the end of the last chapter instead.
    position = {epub->getSpineItemsCount() - 1, 1, 2};
    position.hasResolvedSpineIndex = true;
  }
  syncEngine::noteSleepBook(epub->getPath(), position);
}

void EpubReaderActivity::loadCachedBookmarks() {
  cachedBookmarks.clear();
  if (!epub) {
    currentPageBookmarked = false;
    return;
  }

  const auto status = BookmarkFile::load(epub->getPath(), cachedBookmarks);
  bookmarkLoadUnavailable = status == BookmarkFile::LoadResult::Unavailable ||
                            status == BookmarkFile::LoadResult::LoadedWithWarning;
  if (status == BookmarkFile::LoadResult::Recovered) bookmarkRecoveredNoticePending = true;
  updateBookmarkFlag();
}

void EpubReaderActivity::addBookmark() {
  bookmarkUnavailable = false;
  if (!section || !epub || bookmarkLoadUnavailable) {
    bookmarkUnavailable = true;
    return;
  }
  LOG_DBG("ERS", "Toggle bookmark at spine %d, page %d", currentSpineIndex, section ? section->currentPage : -1);
  int currentPage;
  int pageCount;
  {
    RenderLock lock;
    pageCount = section->estimatedTotalPages();
    currentPage = section->currentPage;
  }

  SavedProgressPosition progress = ProgressMapper::toSavedProgress(epub, getCurrentPosition());
  const ProgressRange pageRange = getPageProgressRange(epub, currentSpineIndex, currentPage, pageCount);
  const auto currentImage = currentImageSpineIndex == currentSpineIndex ? currentPageImagePosition : std::nullopt;

  // Legacy page numbers have no layout identity. A matching page or
  // percentage is insufficient evidence to delete a particular bookmark.
  if (std::any_of(cachedBookmarks.begin(), cachedBookmarks.end(), [&](const BookmarkEntry& b) {
        return !b.unverifiedOwnership && !b.hasImagePosition && !b.verifiedTextPosition &&
               bookmarkMatchesProgress(b, currentSpineIndex, currentPage, pageCount, pageRange, currentImage, std::nullopt);
      })) {
    bookmarkUnavailable = true;
    return;
  }
  const size_t bookmarkCountBeforeToggle = cachedBookmarks.size();
  cachedBookmarks.erase(std::remove_if(cachedBookmarks.begin(), cachedBookmarks.end(),
                                       [&](const BookmarkEntry& b) {
                                         const auto anchor = b.verifiedTextPosition && b.computedSpineIndex == currentSpineIndex
                                             ? section->getPageForVisibleTextOffset(b.visibleTextOffset) : std::nullopt;
                                         return bookmarkMatchesProgress(b, currentSpineIndex, currentPage, pageCount,
                                                                        pageRange, currentImage, anchor);
                                       }),
                        cachedBookmarks.end());
  if (cachedBookmarks.size() != bookmarkCountBeforeToggle) {
    bookmarkRemoved = true;
    currentPageBookmarked = false;
  } else {
    std::string pageText;
    if (currentPage >= 0 && currentPage < pageCount) {
      pageText = section->getTextFromSectionFile();
    }
    BookmarkEntry entry;
    entry.percentage = progress.percentage;
    entry.xpath = progress.xpath;
    entry.summary = BookmarkUtil::sanitizeBookmarkSummary(pageText);
    entry.computedSpineIndex = currentSpineIndex;
    entry.computedChapterPageCount = pageCount;
    entry.computedChapterProgress = currentPage;
    const std::optional<uint32_t> offset =
        currentPageVisibleOffset.has_value() ? currentPageVisibleOffset
        : (currentPage >= 0 && currentPage < section->pageCount)
            ? section->getVisibleTextOffsetForPage(static_cast<uint16_t>(currentPage))
            : std::nullopt;
    // A visible-text offset alone cannot distinguish image-only pages.
    if (!offset || currentPageUnanchoredImage) {
      bookmarkUnavailable = true;
      return;
    }
    entry.visibleTextOffset = *offset;
    entry.hasVisibleTextOffset = true;
    entry.verifiedTextPosition = !currentImage;
    if (currentImage) {
      auto page = section->loadPage(currentPage);
      if (!page || !page->containsImageSourcePosition({currentImage->sourceOffset, currentImage->occurrence})) {
        bookmarkUnavailable = true;
        return;
      }
      entry.hasImagePosition = true;
      entry.imageSourceOffset = currentImage->sourceOffset;
      entry.imageOccurrence = currentImage->occurrence;
      entry.imageChapterCrc = currentImage->chapterCrc;
      entry.imageChapterSize = currentImage->chapterSize;
    }
    cachedBookmarks.insert(cachedBookmarks.begin(), entry);
    bookmarkRemoved = false;
    currentPageBookmarked = true;
  }

  if (!BookmarkFile::save(epub->getPath(), cachedBookmarks)) {
    LOG_ERR("ERS", "Failed to save bookmarks");
    bookmarkUnavailable = true;
    loadCachedBookmarks();
  }
  requestUpdate();
}

void EpubReaderActivity::updateBookmarkFlag() {
  if (!section || !epub || cachedBookmarks.empty()) {
    currentPageBookmarked = false;
    return;
  }
  const int pageCount = section->estimatedTotalPages();
  const ProgressRange pageRange = getPageProgressRange(epub, currentSpineIndex, section->currentPage, pageCount);
  const auto currentImage = currentImageSpineIndex == currentSpineIndex ? currentPageImagePosition : std::nullopt;
  currentPageBookmarked = std::any_of(cachedBookmarks.begin(), cachedBookmarks.end(), [&](const BookmarkEntry& b) {
    const auto anchor = b.verifiedTextPosition && b.computedSpineIndex == currentSpineIndex
                            ? section->getPageForVisibleTextOffset(b.visibleTextOffset) : std::nullopt;
    return (b.hasImagePosition || b.verifiedTextPosition) &&
           bookmarkMatchesProgress(b, currentSpineIndex, section->currentPage, pageCount, pageRange, currentImage, anchor);
  });
}

ScreenshotInfo EpubReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Epub;
  if (cacheClearExitInfo) return *cacheClearExitInfo;
  if (epub) {
    snprintf(info.title, sizeof(info.title), "%s", epub->getTitle().c_str());
    info.spineIndex = currentSpineIndex;
  }
  // With the section released (reader left from the chapter list), the saved position stands in.
  const ChapterPosition position = chapterPosition();
  if (section || position.hasTotal()) {
    info.currentPage = position.displayPage();
    info.totalPages = position.totalPages;
    if (epub && epub->getBookSize() > 0 && position.hasTotal()) {
      info.progressPercent = bookPercentFor(position);
      // 100 only on the last page of a fully laid-out chapter: rounding must not
      // report a long book finished early. Without the section that is unknown.
      const bool lastPage = section && currentSpineIndex == epub->getSpineItemsCount() - 1 && !section->isBuilding() &&
                            !section->isPartial() && position.displayPage() >= position.totalPages;
      const float chapterEnd = static_cast<float>(position.displayPage()) / static_cast<float>(position.totalPages);
      const int endPct = static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterEnd) * 100.0f);
      info.endProgressPercent = lastPage ? 100 : std::clamp(endPct, 0, 99);
    }
  }
  if (isAtEndOfBook()) info.endProgressPercent = 100;
  return info;
}

bool EpubReaderActivity::onLastPageOfBook() const {
  if (!epub || !section || section->isBuilding() || section->isPartial()) return false;
  const int total = section->estimatedTotalPages();
  return currentSpineIndex == epub->getSpineItemsCount() - 1 && total > 0 && section->currentPage >= total - 1;
}

int EpubReaderActivity::pageEndPercent() const {
  if (!epub || !section) return 0;
  const int total = section->estimatedTotalPages();
  const float chapterEnd =
      total > 0 ? std::clamp(static_cast<float>(section->currentPage + 1) / static_cast<float>(total), 0.0f, 1.0f)
                : 0.0f;
  // Rounding must not report a book finished before its last page.
  if (onLastPageOfBook()) return 100;
  return std::clamp(static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterEnd) * 100.0f + 0.5f), 0, 99);
}

int EpubReaderActivity::getProgressBasisPoints() const {
  if (isAtEndOfBook()) return 10000;
  if (!epub || !section || epub->getBookSize() == 0) return getProgressPercent() * 100;
  const int totalPages = section->estimatedTotalPages();
  if (totalPages <= 0) return getProgressPercent() * 100;
  if (onLastPageOfBook()) return 10000;
  const float chapterProgress = static_cast<float>(section->currentPage) / static_cast<float>(totalPages);
  const int basisPoints =
      static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterProgress) * 10000.0f + 0.5f);
  return std::clamp(basisPoints, 0, 10000);
}

CrossPointPosition EpubReaderActivity::getCurrentPosition() const {
  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->estimatedTotalPages() : cachedChapterTotalPageCount;
  std::optional<uint16_t> paragraphIndex;
  if (section && currentPage >= 0 && currentPage < section->pageCount) {
    const uint16_t paragraphPage =
        currentPage > 0 ? static_cast<uint16_t>(currentPage - 1) : static_cast<uint16_t>(currentPage);
    if (const auto pIdx = section->getParagraphIndexForPage(paragraphPage)) {
      paragraphIndex = *pIdx;
    }
  }

  CrossPointPosition localPos = {currentSpineIndex, currentPage, totalPages};
  localPos.hasResolvedSpineIndex = true;
  localPos.hasMappedPage = true;
  localPos.isImageAnchor = (currentImageSpineIndex == currentSpineIndex && currentPageImagePosition.has_value()) ||
                           currentPageUnanchoredImage ||
                           (!section && currentSpineIndex == cachedSpineIndex &&
                            (cachedImagePosition.has_value() || cachedUnanchoredImage));
  if (section && currentPage >= 0 && currentPage < section->pageCount) {
    if (const auto offset = section->getVisibleTextOffsetForPage(static_cast<uint16_t>(currentPage))) {
      localPos.visibleTextOffset = *offset;
      localPos.hasVisibleTextOffset = true;
    }
  }
  if (paragraphIndex.has_value()) {
    localPos.paragraphIndex = *paragraphIndex;
    localPos.hasParagraphIndex = true;
  }
  return localPos;
}
