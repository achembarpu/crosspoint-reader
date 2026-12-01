#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Epub.h"
#include "Page.h"
#include "ReaderRenderSpec.h"
#include "SectionAnchorMap.h"
#include "SectionBuildPageTable.h"
#include "SectionCacheHeader.h"
#include <ShapedFontManifest.h>
#include "blocks/ImageBlock.h"

class Page;
class GfxRenderer;
class ChapterHtmlSlimParser;
class CssParser;

class Section {
  std::shared_ptr<Epub> epub;
  const int spineIndex;
  GfxRenderer& renderer;
  std::string filePath;
  HalFile file;

  bool writeSectionFileHeader(const ReaderRenderSpec& spec);

  // Owns the active parser, the strings it references, and the table of completed pages.
  struct BuildContext {
    std::unique_ptr<ChapterHtmlSlimParser> parser;
    sectionCache::BuildPageTable lut;
    shapedFontManifest::Collector shapedFaces;
    int sectionFontId = 0;
    std::string parsePath;
    std::string contentBase;
    std::string imageBasePath;
    std::string htmlPath;
    std::string tmpHtmlPath;
    std::string outputPath;
    bool reusedHtml = false;
    bool parseComplete = false;
    bool outputFailed = false;
    CssParser* cssParser = nullptr;
    // HTML byte progress, for estimating the section's total page count while it's still building.
    uint32_t bytesConsumed = 0;
    uint32_t totalBytes = 0;
    // Exponentially-smoothed page-count estimate (0 = not yet seeded) and the bytesConsumed at its
    // last update. The raw byte-ratio estimate jitters as the build crosses dense/sparse regions;
    // the EMA is stepped once per build advance (not per redraw) to damp that wobble.
    float smoothedEstimate = 0;
    uint32_t smoothedAtConsumed = 0;
  };
  bool onPageComplete(BuildContext& build, const Page& page, uint16_t paragraphIndex, uint16_t listItemIndex,
                      uint32_t visibleTextOffset);
  std::unique_ptr<BuildContext> build_;
  bool buildComplete_ = false;
  bool alternateSelected_ = false;
  bool hasPublishedCache_ = false;
  bool hasShapedManifest_ = false;
  bool slotUnavailable_ = false;
  // Pages laid out by the active build (== build_->lut.size()). Distinct from pageCount,
  // which is the pages *available to read* and also counts a loaded partial file's pages.
  uint16_t builtPageCount_ = 0;
  std::optional<ImageSourcePosition> imageTarget_;
  std::optional<uint16_t> imageTargetPage_;
  // A partial section file (suspended build from a previous session) is loaded at filePath.
  // Its pages 0..partialPageCount_-1 are readable while a rebuild extends past them.
  bool partial_ = false;
  uint16_t partialPageCount_ = 0;
  // Parse watermark from the partial's trailer, for estimating the total page count.
  uint32_t partialBytesConsumed_ = 0;
  uint32_t partialTotalBytes_ = 0;
  bool finalizeBuild();
  // Write the LUTs/anchor map (and, for a partial, the watermark trailer), patch the
  // header, sync the contents, then publish by stamping the version byte.
  bool commitBuildFile(uint8_t version, uint32_t bytesConsumed, uint32_t totalBytes);
  std::string primarySlotPath() const;
  std::string otherSlotPath() const;
  sectionCache::LoadResult selectPublishedSlot(const ReaderRenderSpec& spec, bool ignoreLayout);
  bool openBuildSlot(BuildContext& ctx, const ReaderRenderSpec& spec);
  void discardBuildSlot(const std::string& path);
  std::unique_ptr<Page> loadPageAt(const std::string& path, int page, bool legacy = false) const;
  // Read a page already laid out by the in-progress build (page < build LUT size), from
  // the partially written slot without disturbing the build's write cursor.
  std::unique_ptr<Page> loadPageDuringBuild(int page);
  bool openAnchorMap(HalFile& anchorFile, uint16_t& count, uint32_t& mapEnd, uint16_t& mapPages) const;
  bool validateShapedLookup(HalFile& file) const;

 public:
  uint16_t pageCount = 0;
  int currentPage = 0;

  // Constructor and destructor are out-of-line: BuildContext holds a unique_ptr to the
  // forward-declared ChapterHtmlSlimParser, whose full definition is only visible in the .cpp.
  explicit Section(const std::shared_ptr<Epub>& epub, int spineIndex, GfxRenderer& renderer);
  ~Section();
  sectionCache::LoadResult loadSectionFile(const ReaderRenderSpec& spec);
  sectionCache::LoadResult loadSectionFileForLookup();
  bool createSectionFile(const ReaderRenderSpec& spec, const std::function<void()>& popupFn = nullptr);

  // Incremental build: lay out the section a few pages at a time so a large chapter
  // can show its first page immediately and keep the UI responsive while the rest
  // builds. createSectionFile() above is the one-shot wrapper over these.
  //   if (!startBuild(...)) fail;
  //   each tick: buildSomeMore(N); render up to pageCount; when isBuildComplete() stop.
  bool startBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn = nullptr);
  // Lay out up to maxPages more pages (maxPages <= 0 = build to completion). Returns
  // false on error (the build is abandoned). Sets isBuildComplete() when finished.
  // yieldNow, when given, is asked after every parse step (1 KB of HTML, whose callbacks may
  // lay out and write several pages); true ends the call early so the caller can serve input.
  // The next call resumes parsing or publishes a completed parse.
  bool buildSomeMore(int maxPages, bool (*yieldNow)(const void*) = nullptr, const void* context = nullptr);
  bool isBuilding() const { return static_cast<bool>(build_); }
  bool isBuildComplete() const { return buildComplete_; }
  // Best-known total page count: the exact pageCount once finalized, or a smoothed byte-based
  // estimate (pages so far scaled by totalBytes/bytesConsumed, damped by an EMA) while a giant spine
  // is still building, so "page X of Y" / progress don't read off the small build watermark.
  uint16_t estimatedTotalPages() const;
  // Setup failures can retain the last readable partial for a later retry.
  void abandonBuild(bool discardPartial = true);
  // A read failure makes the in-progress file unsafe to publish. Stop the
  // build without replacing the last committed section or removing the uncommitted slot.
  void stopBuildAfterReadFailure();
  // Persist an in-progress build as a partial section file (version sentinel + LUTs +
  // watermark trailer) instead of discarding it, so the next open of this spine can show
  // its pages instantly and only rebuild in the background. Called by the destructor, so
  // any teardown path (exit, sleep, navigation) keeps the work already done. Keeps a
  // pre-existing partial when it covers more pages than this build reached.
  void suspendBuild();
  // True when a partial file was loaded: pageCount is a watermark, not the chapter total.
  bool isPartial() const { return partial_; }
  bool isSlotUnavailable() const { return slotUnavailable_; }

  // Unified page read: from the active build if it has reached the page, otherwise from
  // the on-disk file (finalized section, or a partial the rebuild hasn't caught up to).
  std::unique_ptr<Page> loadPage(int page);
  // Read a checked old-layout page before rebuilding a legacy position.
  std::unique_ptr<Page> loadOldLayoutPage(const ReaderRenderSpec& spec, int page) const;
  // Read only source-position metadata from one unambiguous shaped v80 slot.
  // The returned value cannot be rendered and does not trust the current font.
  std::optional<PageRecoveryPosition> loadOldShapedPosition(const ReaderRenderSpec& spec, int page) const;
  bool hasUnresolvedBuildFile() const;
  bool isSectionDefinitelyAbsent() const;
  void setImageTarget(ImageSourcePosition target) {
    imageTarget_ = target;
    imageTargetPage_.reset();
  }
  std::optional<uint16_t> imageTargetPage() const { return imageTargetPage_; }

  std::string getTextFromSectionFile();

  // Resolve an anchor from the in-progress build first, then the on-disk anchor map
  // (covers finalized sections and partials from a previous session).
  sectionCache::AnchorResult findAnchor(const std::string& anchor) const;
  // Select a TOC boundary without reopening the anchor map for every story.
  int getTocIndexForPage(int page, bool* fallbackAnchorAhead = nullptr) const;

  // True if this spine's unzipped HTML is already cached, so a build won't pay the (multi-second on a
  // giant spine) zip inflation. Lets the reader skip the indexing popup on a fast reopen/rebuild.
  bool hasHtmlCache() const;

  // Look up the page number for an anchor id from the section cache file.
  sectionCache::AnchorResult getPageForAnchor(const std::string& anchor) const;

  // Look up an anchor among the pages built so far by the in-progress build, so an anchor jump
  // (TOC / chapter select, usually the chapter top = page 0) can resolve without laying out the
  // whole chapter. Returns nullopt if the anchor hasn't been reached yet (build more) or no build.
  std::optional<uint16_t> findAnchorDuringBuild(std::string_view anchor) const;

  // Get the page count from the section cache file without fully loading it.
  std::optional<uint16_t> getCachedPageCount() const;

  // Look up the page number for a synthetic paragraph index from XPath p[N].
  std::optional<uint16_t> getPageForParagraphIndex(uint16_t pIndex, bool* readFailure = nullptr) const;

  // Look up the page number for a running list-item index from the li LUT.
  std::optional<uint16_t> getPageForListItemIndex(uint16_t liIndex, bool* readFailure = nullptr) const;

  // Look up the synthetic paragraph index for the given rendered page.
  std::optional<uint16_t> getParagraphIndexForPage(uint16_t page, bool* readFailure = nullptr) const;

  // Exact zero-based visible Unicode-codepoint offset where a rendered page
  // starts. Available from both an active build and finalized/partial caches.
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t page, bool* readFailure = nullptr) const;

  // Derive the local page containing an exact visible-text offset. When
  // preferFirstAtOffset is true, ties caused by zero-width content such as an
  // image-only page select the first page at that offset.
  std::optional<uint16_t> getPageForVisibleTextOffset(uint32_t offset, bool preferFirstAtOffset = false,
                                                      bool* readFailure = nullptr) const;

  // True once the active build has laid out a page starting at or past `offset`, i.e.
  // getPageForVisibleTextOffset() can resolve it from the build without laying out more.
  // Lets a caller build to a content target instead of a page number, which is what a
  // re-pagination needs: the old page index no longer names the same content.
  // False with no build running -- there is nothing left to wait for, so the on-disk
  // cache answers directly.
  bool buildReachedVisibleTextOffset(uint32_t offset) const {
    return build_ && !build_->lut.empty() && offset <= build_->lut.back().visibleTextOffset;
  }
};
