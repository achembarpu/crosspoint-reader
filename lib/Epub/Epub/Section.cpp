#include "Section.h"

#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include <HalPerformanceTrace.h>
#endif

#include <BufferedFile.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>
#include <ShapedFontManifest.h>

#include <algorithm>
#include <cstring>
#include <limits>

#include "Epub/css/CssParser.h"
#include "Page.h"
#include "SectionPath.h"
#include "SectionReplacement.h"
#include "SectionShapedManifest.h"
#include "SectionTableWriter.h"
#include "hyphenation/Hyphenator.h"
#include "parsers/ChapterHtmlSlimParser.h"

namespace {
// v28: text decoration bits now include line-through in serialized wordStyles.
// v29: TextBlock word data stored as one flat arena (offset table + NUL-terminated
// text blob) instead of length-prefixed strings and per-field arrays.
// v30: Arabic shaping changed both drawing and measurement (getTextAdvanceX now
//      measures the shaped visual text); cached word positions from v29 no longer
//      match what drawText renders.
// v32: ImageBlock serializes the book-internal source href after the cache path
//      (lazy extraction: images are header-probed at build time and extracted on
//      first render).
// v33: Support <ruby> and <rt> tags. Skip <rp> tags
// v34: Word gaps are only suppressed for tokens glued in the source, so spaces between
//      Hangul words survive again; ruby element boundaries carry the continuation flag
//      instead. Invalidates v33 caches, whose word positions have the spaces collapsed.

// v34: <br> handling changed layout — a <br> after text is now a margin-stripped
//      line break (browser-like) and only a <br> whose block stays empty injects
//      the scene-break gap, so cached pages laid out by older versions no longer
//      match. Keeps <br>-per-paragraph books (common CJK formatting) from
//      re-adding container spacing at every paragraph.
// v35: Persist a uint32_t visible-text start offset for every page.
// v36: Ruby and CJK justification layout changes invalidate cached word positions.
// v37: Footnote href records grew from 96 to 256 bytes.
// v38: Focus Reading line breaking changed — a visible hyphen/dash inside a word is now a
//      break opportunity, and hyphenation of a focus-split word considers the whole word
//      instead of only its regular-weight suffix. Pages cached by older versions were laid
//      out with the previous, more restrictive break set and no longer match.
// v39: Image top margin is clamped so a full-viewport-height image cannot
//      overflow the page bottom; older caches can hold placements that panels
//      with no bottom inset refuse to draw.
// v40: Ruby groups remain intact when a large text block is soft-flushed.
// v41: Simple HTML table rows are laid out as positioned columns instead of
//      flattened paragraphs with synthetic row/cell labels.
// v42: Closing a block strips inherited vertical margins and padding.
// v43: Paragraph base direction excludes direction changes from inline elements.
// v44: Persist internal-link rectangles with each page for touch navigation.
// v45: Internal EPUB links preserve CSS superscript/subscript positioning.
// v46: Ordered lists number their items, list-style-type: none suppresses markers,
//      and <ul>/<ol> containers contribute their own margins/padding to child insets.
// v47: Word and character spacing in the header (cache validation); cached BlockStyle stores only character spacing.
// v48: Hangul words wrap at spaces; with hyphenation on they may also split at a line end.
//      Justification no longer stretches between syllables.
// v49 was used by pre-release builds with a different header layout.
// v50: Paragraph indentation width in the header for cache validation.
// v51: Preserve paragraph continuity and top spacing across soft flushes.
// v52: Missing full-block and black-square symbols now have visible widths.
// v53: Persist per-word source ranges alongside the redaction layout changes.
// v54: Source ranges retain codepoints absorbed by NFC composition.
// v55: Persist the first logical word of each paragraph for clipping separators.
// v56: Rendering layout (fonts per word, drop caps, border boxes).
// v57: Includes explicit hyphen/dash line breaks and invalidates both v56 layouts.
// v58: Rebuild sections for corrected rendering layout and footnote placement.
// v59: Preserve stored CSS styles during low-heap layout.
// v60: Text running into a block or heading start stays in its own paragraph.
// Earlier GIF/table development builds also used versions 60 through 62.
// v63: Rebuild for corrected paragraph boundaries and supported static GIF images.
// v64: Explicit font inheritance preserves parent emphasis and changes text layout.
// v65: Count literal spaces after hyphens and ellipses when justifying text.
// v66: Omit carried no-break spaces at the start of wrapped lines.
// v67: Count only stretchable literal spaces after visual text reordering.
// v68: Leave text below drop caps unsplit until it is laid out at full width.
// v69: Line spacing multiplies font size instead of advanceY.
// v70: SD-font layout rounds each scaled glyph advance to match drawing.
// v71: Focus split offsets follow the visual run order for RTL words.
// v72: Make ruby rendering closer to how Chromium renders ruby by default.
// v73: TrueType vector fonts load and advance .notdef for missing glyphs.
// v74: TrueType advances defer rounding until pixel placement.
// v75: Improve justified line breaks and spacing, and fix inline font boundaries.
// v76: Restore full justification and add balanced spacing.
// v77: Improve short final lines for left- and right-aligned text.
// v78: Compact section line encoding.
// v79: Headings are not hyphenated.
// v80: Bind generated sections to the checked CSS generation. Legacy v78/v79
// files stay at their original paths and are used only for saved-position recovery.
constexpr uint8_t SECTION_FILE_VERSION = 80;
// A build's slot has version zero until all pages and tables have synced.
constexpr uint8_t SECTION_FILE_INCOMPLETE_VERSION = 0;
// Written when a build is suspended partway (reader exited or device slept mid-build).
// The file carries valid pages 0..pageCount-1, all LUTs, and a trailer with the parse
// watermark (bytesConsumed, totalBytes) appended after the li LUT. loadSectionFile
// accepts it so a resume shows those pages instantly; the reader extends it by
// rebuilding in the background. Uses the same header layout as SECTION_FILE_VERSION,
// so finalized files are untouched by this feature; older firmware treats the sentinel
// as an unknown version and rebuilds, which is a safe downgrade.
// MUST change in lockstep with SECTION_FILE_VERSION: the sentinel IS the partial's
// format version, so a stale-format partial otherwise passes the header check and
// only fails (noisily, via the block-decode error path) when a page is loaded.
// Derived so the pairing can't be forgotten: 0xFE for v28, 0xFD for v29, ...
constexpr uint8_t SECTION_FILE_PARTIAL_VERSION = 0xFE - (SECTION_FILE_VERSION - 28);
constexpr uint32_t HEADER_SIZE = sectionCache::HEADER_SIZE;
constexpr char ALTERNATE_SUFFIX[] = ".alt.bin";

std::unique_ptr<char[]> makeSectionBackupPath(const std::string& path) {
  if (path.size() > 764 || path.find('\0') != std::string::npos) {
    LOG_ERR("SCT", "Invalid section recovery path");
    return nullptr;
  }
  auto result = makeUniqueNoThrow<char[]>(path.size() + 5);
  if (!result) {
    LOG_ERR("SCT", "OOM: section recovery path (%u bytes)", static_cast<unsigned>(path.size() + 5));
    return nullptr;
  }
  memcpy(result.get(), path.data(), path.size());
  memcpy(result.get() + path.size(), ".bak", 5);
  return result;
}

struct SectionReplacementStorage {
  bool exists(const char* path) { return Storage.exists(path); }
  bool definitelyAbsent(const char* path) {
    const size_t length = strnlen(path, 769);
    if (length < 2 || length > 768) return false;
    auto current = makeUniqueNoThrow<char[]>(length + 1);
    if (!current) {
      LOG_ERR("SCT", "OOM: section path check (%u bytes)", static_cast<unsigned>(length + 1));
      return false;
    }
    memcpy(current.get(), path, length + 1);
    while (true) {
#if defined(SIMULATOR)
      if (Storage.isPathDefinitelyAbsent(std::string(current.get()))) return true;
#else
      if (Storage.isPathDefinitelyAbsentChecked(current.get())) return true;
#endif
      char* slash = strrchr(current.get(), '/');
      if (!slash || slash == current.get()) return false;
      *slash = '\0';
    }
  }
  bool definitelyAbsentBoth(const char* first, const char* second) {
#if defined(SIMULATOR)
    return definitelyAbsent(first) && definitelyAbsent(second);
#else
    return Storage.arePathsDefinitelyAbsentChecked(first, second);
#endif
  }
  bool rename(const char* from, const char* to) {
    // SdFat creates the destination with O_EXCL. The simulator uses POSIX
    // rename, so check its destination under the same storage lock.
#if defined(SIMULATOR)
    HalStorage::ExclusiveStorage lock;
    if (!definitelyAbsent(to)) return false;
#endif
    return Storage.rename(from, to);
  }
  bool remove(const char* path) {
    if (Storage.remove(path)) return true;
    LOG_ERR("SCT", "Failed to remove section recovery file");
    return false;
  }
  sectionCache::FileRelation relation(const char* first, const char* second) {
    HalFile file;
    if (!Storage.openFileForRead("SCT", first, file)) return sectionCache::FileRelation::SameOrUnknown;
    const uint32_t clusterA = file.firstCluster();
    if (!file.close() || clusterA == 0 || !Storage.openFileForRead("SCT", second, file))
      return sectionCache::FileRelation::SameOrUnknown;
    const uint32_t clusterB = file.firstCluster();
    if (!file.close() || clusterB == 0 || clusterA == clusterB) return sectionCache::FileRelation::SameOrUnknown;
    return sectionCache::FileRelation::Different;
  }
};

bool readManifestBytes(void* context, uint64_t position, uint8_t* bytes, size_t count) {
  auto& file = *static_cast<HalFile*>(context);
  return position <= SIZE_MAX && file.seek(static_cast<size_t>(position)) &&
         file.read(bytes, count) == static_cast<int>(count);
}

sectionCache::LoadResult inspectManifestForRecovery(HalFile& file, uint32_t offset, uint32_t length, void*) {
  return shapedFontManifest::inspectForRecovery(readManifestBytes, &file, offset, length) ==
                 shapedFontManifest::Result::Valid
             ? sectionCache::LoadResult::Loaded
             : sectionCache::LoadResult::Unavailable;
}

sectionCache::LoadResult validateManifestForSelection(HalFile& file, uint32_t offset, uint32_t length, void* context) {
  const auto resolve = [](void* ctx, int32_t fontId, uint8_t style, shapedFontIdentity::Digest& digest) {
    return static_cast<GfxRenderer*>(ctx)->prepareShapedFace(fontId, style, digest);
  };
  switch (shapedFontManifest::validate(readManifestBytes, &file, offset, length, resolve, context)) {
    case shapedFontManifest::Result::Valid:
      return sectionCache::LoadResult::Loaded;
    case shapedFontManifest::Result::Changed:
      return sectionCache::LoadResult::Rebuild;
    case shapedFontManifest::Result::Unavailable:
    case shapedFontManifest::Result::Invalid:
      return sectionCache::LoadResult::Unavailable;
  }
  return sectionCache::LoadResult::Unavailable;
}

struct SlotInspection {
  sectionCache::LoadResult result = sectionCache::LoadResult::Unavailable;
  sectionCache::Header header;
  bool present = false;
  bool hasData = false;
};

SlotInspection inspectSlot(const std::string& path, const ReaderRenderSpec& spec, bool ignoreLayout,
                           bool checkAbsence = true, bool allowPrevious = false, bool legacyOnly = false,
                           sectionCache::ValidateManifest<HalFile> validateManifest = nullptr,
                           void* manifestContext = nullptr) {
  using sectionCache::LoadResult;
  SlotInspection slot;
  auto cached = Storage.open(path.c_str(), O_RDONLY);
  if (!cached) {
    SectionReplacementStorage storage;
    if (checkAbsence && storage.definitelyAbsent(path.c_str())) slot.result = LoadResult::Rebuild;
    return slot;
  }
  slot.present = true;
  if (cached.isDirectory()) return slot;
  slot.hasData = cached.size() != 0;
  slot.result = !slot.hasData ? LoadResult::Rebuild
                : legacyOnly  ? sectionCache::readHeader(cached, spec, 79, 203, slot.header, true)
                              : sectionCache::readHeader(cached, spec, SECTION_FILE_VERSION,
                                                         SECTION_FILE_PARTIAL_VERSION, slot.header, ignoreLayout,
                                                         allowPrevious, validateManifest, manifestContext);
  // Versions 78 and 79 use the same page encoding. Read them only for
  // recovery; a generated section must match all CSS generation bytes.
  if (allowPrevious && ignoreLayout && slot.hasData && slot.result == LoadResult::Rebuild) {
    if (!legacyOnly)
      slot.result =
          cached.seek(0) ? sectionCache::readHeader(cached, spec, 79, 203, slot.header, true) : LoadResult::Unavailable;
    if (slot.result == LoadResult::Rebuild)
      slot.result =
          cached.seek(0) ? sectionCache::readHeader(cached, spec, 78, 204, slot.header, true) : LoadResult::Unavailable;
  }
  if (!cached.close()) slot.result = LoadResult::Unavailable;
  return slot;
}

bool removeSectionSlot(const std::string& path) {
  if (Storage.remove(path.c_str())) return true;
  SectionReplacementStorage storage;
  return storage.definitelyAbsent(path.c_str());
}
}  // namespace

// Out-of-line so the unique_ptr<ChapterHtmlSlimParser> in BuildContext can be
// constructed/destroyed where the parser's full definition is visible.
Section::Section(const std::shared_ptr<Epub>& epub, const int spineIndex, GfxRenderer& renderer)
    : epub(epub),
      spineIndex(spineIndex),
      renderer(renderer),
      filePath(epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ".g.bin") {}

// Suspend any in-progress build so every section.reset() / navigation / sleep path
// persists the pages already laid out as a partial .bin instead of discarding them
// (no-op once a build has completed or never started).
Section::~Section() { suspendBuild(); }

bool Section::onPageComplete(BuildContext& build, const Page& page, const uint16_t paragraphIndex,
                             const uint16_t listItemIndex, const uint32_t visibleTextOffset) {
  if (!file) return false;
  const auto recorded = [](void* context, int fontId, uint8_t style) {
    return static_cast<const shapedFontManifest::Collector*>(context)->contains(fontId, style);
  };
  if (!page.visitShapedFaces(build.sectionFontId, recorded, &build.shapedFaces)) {
    LOG_ERR("SCT", "Page refers to an unrecorded shaped face");
    return false;
  }

  const uint32_t position = file.position();
  if (position == 0 || !page.serialize(file)) {
    LOG_ERR("SCT", "Failed to serialize page %u", builtPageCount_);
    return false;
  }
  if (!build.lut.tryAppend({position, paragraphIndex, listItemIndex, visibleTextOffset})) {
    LOG_ERR("SCT", "Could not record section page %u", builtPageCount_);
    return false;
  }
  if (imageTarget_ && !imageTargetPage_ && page.containsImageSourcePosition(*imageTarget_)) {
    imageTargetPage_ = builtPageCount_;
  }
  LOG_DBG("SCT", "Page %u processed", builtPageCount_);

  builtPageCount_++;
  // A rebuild over a partial raises the readable page count only beyond its watermark.
  if (builtPageCount_ > pageCount) pageCount = builtPageCount_;
  return true;
}

bool Section::writeSectionFileHeader(const ReaderRenderSpec& spec) {
  if (!file) {
    LOG_DBG("SCT", "File not open for writing header");
    return false;
  }
  static_assert(
      HEADER_SIZE == sizeof(SECTION_FILE_VERSION) + sizeof(spec.fontId) + sizeof(spec.lineCompression) +
                         sizeof(spec.extraParagraphSpacing) + sizeof(spec.paragraphIndentSpaces) +
                         sizeof(spec.paragraphAlignment) + sizeof(spec.viewportWidth) + sizeof(spec.viewportHeight) +
                         sizeof(pageCount) + sizeof(spec.hyphenationEnabled) + sizeof(spec.embeddedStyle) +
                         sizeof(spec.imageRendering) + sizeof(spec.focusReadingEnabled) +
                         sizeof(spec.characterSpacing) + sizeof(spec.wordSpacingPercent) + sizeof(spec.cssGeneration) +
                         sizeof(READER_LAYOUT_REVISION) + sectionCache::SHAPED_IDENTITY_BYTES + sizeof(uint32_t) +
                         sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint32_t),
      "Header size mismatch");
  // Written as the incomplete sentinel; finalizeBuild() patches it to
  // SECTION_FILE_VERSION as the last step, committing the file.
  return serialization::tryWritePod(file, SECTION_FILE_INCOMPLETE_VERSION) &&
         serialization::tryWritePod(file, spec.fontId) && serialization::tryWritePod(file, spec.lineCompression) &&
         serialization::tryWritePod(file, spec.extraParagraphSpacing) &&
         serialization::tryWritePod(file, spec.paragraphIndentSpaces) &&
         serialization::tryWritePod(file, spec.paragraphAlignment) &&
         serialization::tryWritePod(file, spec.viewportWidth) &&
         serialization::tryWritePod(file, spec.viewportHeight) &&
         serialization::tryWritePod(file, spec.hyphenationEnabled) &&
         serialization::tryWritePod(file, spec.embeddedStyle) &&
         serialization::tryWritePod(file, spec.imageRendering) &&
         serialization::tryWritePod(file, spec.focusReadingEnabled) &&
         serialization::tryWritePod(file, spec.characterSpacing) &&
         serialization::tryWritePod(file, spec.wordSpacingPercent) &&
         serialization::tryWritePod(file, spec.cssGeneration) &&
         serialization::tryWritePod(file, READER_LAYOUT_REVISION) &&
         serialization::tryWritePod(file, static_cast<uint8_t>(0)) &&
         serialization::tryWritePod(file, static_cast<uint32_t>(0)) &&
         serialization::tryWritePod(file, static_cast<uint32_t>(0)) && serialization::tryWritePod(file, pageCount) &&
         serialization::tryWritePod(file, static_cast<uint32_t>(0)) &&
         serialization::tryWritePod(file, static_cast<uint32_t>(0)) &&
         serialization::tryWritePod(file, static_cast<uint32_t>(0)) &&
         serialization::tryWritePod(file, static_cast<uint32_t>(0)) &&
         serialization::tryWritePod(file, static_cast<uint32_t>(0));
}

std::string Section::primarySlotPath() const {
  if (!alternateSelected_) return filePath;
  return filePath.substr(0, filePath.size() - (sizeof(ALTERNATE_SUFFIX) - 1)) + ".bin";
}

std::string Section::otherSlotPath() const {
  if (alternateSelected_) return primarySlotPath();
  return filePath.substr(0, filePath.size() - (sizeof(".bin") - 1)) + ALTERNATE_SUFFIX;
}

sectionCache::LoadResult Section::selectPublishedSlot(const ReaderRenderSpec& spec, bool ignoreLayout) {
  using sectionCache::LoadResult;
  HalStorage::ExclusiveStorage lock;
  hasPublishedCache_ = false;
  hasShapedManifest_ = false;
  auto selected =
      inspectSlot(filePath, spec, ignoreLayout, false, false, false, validateManifestForSelection, &renderer);
  if (selected.result != LoadResult::Loaded || selected.header.partial) {
    auto otherPath = otherSlotPath();
    auto other =
        inspectSlot(otherPath, spec, ignoreLayout, false, false, false, validateManifestForSelection, &renderer);
    SectionReplacementStorage storage;
    if (!selected.present && storage.definitelyAbsent(filePath.c_str())) selected.result = LoadResult::Rebuild;
    if (!other.present && storage.definitelyAbsent(otherPath.c_str())) other.result = LoadResult::Rebuild;
    // An unreadable peer could own the user's saved page. Do not select or
    // replace another layout until absence or the peer's identity is known.
    if (selected.result == LoadResult::Unavailable || other.result == LoadResult::Unavailable)
      return LoadResult::Unavailable;
    if (other.result == LoadResult::Loaded &&
        (selected.result != LoadResult::Loaded || sectionCache::preferSectionPeer(selected.header, other.header))) {
      filePath.swap(otherPath);
      alternateSelected_ = !alternateSelected_;
      selected = other;
    } else if (selected.result != LoadResult::Loaded) {
      const auto& primary = alternateSelected_ ? other : selected;
      if (!ignoreLayout && !primary.present && primary.result == LoadResult::Rebuild) {
        // An unowned backup may be the only copy of user recovery context.
        // Leave it untouched and report unavailable.
        const auto primaryPath = primarySlotPath();
        const auto backup = makeSectionBackupPath(primaryPath);
        const auto recovery = backup ? sectionCache::recoverBackup(storage, primaryPath.c_str(), backup.get())
                                     : sectionCache::RecoveryResult::Unavailable;
        if (recovery == sectionCache::RecoveryResult::Unavailable) return LoadResult::Unavailable;
      }
    }
  }
  hasPublishedCache_ = selected.result == LoadResult::Loaded;
  if (!hasPublishedCache_) return selected.result;
  const auto& header = selected.header;
  hasShapedManifest_ = header.manifestLength != 0;
  pageCount = header.pageCount;
  partial_ = header.partial;
  partialPageCount_ = header.partial ? pageCount : 0;
  partialBytesConsumed_ = header.partialBytesConsumed;
  partialTotalBytes_ = header.partialTotalBytes;
  LOG_DBG("SCT", "Deserialization succeeded: %d pages%s", pageCount, header.partial ? " (partial)" : "");
  return LoadResult::Loaded;
}

sectionCache::LoadResult Section::loadSectionFile(const ReaderRenderSpec& spec) {
  ReaderRenderSpec bound = spec;
  if (!epub->getCssGeneration(bound.cssGeneration)) return sectionCache::LoadResult::Unavailable;
  return selectPublishedSlot(bound, false);
}

sectionCache::LoadResult Section::loadSectionFileForLookup() {
  ReaderRenderSpec bound;
  if (!epub->getCssGeneration(bound.cssGeneration)) {
    const auto* css = epub->getCssParser();
    if (!css) return sectionCache::LoadResult::Unavailable;
    switch (css->inspectCache()) {
      case CssParser::CacheStatus::Missing:
      case CssParser::CacheStatus::LegacyComplete:
      case CssParser::CacheStatus::Partial:
      case CssParser::CacheStatus::Invalid:
        return sectionCache::LoadResult::Rebuild;
      default:
        return sectionCache::LoadResult::Unavailable;
    }
  }
  return selectPublishedSlot(bound, true);
}

bool Section::openBuildSlot(BuildContext& ctx, const ReaderRenderSpec& spec) {
  slotUnavailable_ = true;
  using sectionCache::LoadResult;
  HalStorage::ExclusiveStorage lock;
  const auto primary = primarySlotPath();
  const auto backup = makeSectionBackupPath(primary);
  const auto temporary = primary + ".part";
  SectionReplacementStorage storage;
  if (!backup || (!storage.definitelyAbsentBoth(backup.get(), temporary.c_str()) &&
                  !sectionCache::prepareReplacement(storage, primary.c_str(), backup.get(), temporary.c_str()))) {
    LOG_ERR("SCT", "Cannot safely prepare section replacement");
    return false;
  }

  if (!hasPublishedCache_) {
    // Keep an older layout readable until the new layout closes, even when
    // rendering settings changed or this caller has not loaded the section.
    const auto current = inspectSlot(filePath, spec, true, true, true, false, inspectManifestForRecovery);
    if (current.result == LoadResult::Unavailable) return false;
    if (current.result == LoadResult::Loaded) {
      hasPublishedCache_ = true;
    } else {
      auto other = otherSlotPath();
      const auto peer = inspectSlot(other, spec, true, true, true, false, inspectManifestForRecovery);
      if (peer.result == LoadResult::Unavailable) return false;
      if (peer.result == LoadResult::Loaded) {
        filePath.swap(other);
        alternateSelected_ = !alternateSelected_;
        hasPublishedCache_ = true;
      } else if (current.present && !peer.present && peer.result == LoadResult::Rebuild) {
        // An unknown or interrupted primary is not ours to overwrite. Use a
        // definitely absent peer and preserve that primary for recovery.
        filePath.swap(other);
        alternateSelected_ = !alternateSelected_;
      }
    }
  }

  ctx.outputPath = hasPublishedCache_ ? otherSlotPath() : filePath;
  file = Storage.open(ctx.outputPath.c_str(), O_RDWR | O_CREAT | O_EXCL);
  if (file) {
    slotUnavailable_ = false;
    return true;
  }
  const auto output = inspectSlot(ctx.outputPath, spec, true, true, true, false, inspectManifestForRecovery);
  if (!output.present || output.result != LoadResult::Loaded ||
      (output.header.version != SECTION_FILE_VERSION && output.header.version != SECTION_FILE_PARTIAL_VERSION)) {
    LOG_ERR("SCT", "No safely reusable section slot");
    return false;
  }
  // Never free a cluster that is also referenced by another live layout,
  // including either recovery-only legacy slot.
  if (hasPublishedCache_ &&
      storage.relation(filePath.c_str(), ctx.outputPath.c_str()) != sectionCache::FileRelation::Different)
    return false;
  const std::string legacy = epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ".bin";
  const std::string legacyPeer = epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ALTERNATE_SUFFIX;
  for (const auto& path : {legacy, legacyPeer}) {
    const auto old = inspectSlot(path, spec, true, true, true, true);
    if (old.result == LoadResult::Unavailable ||
        (old.present && old.hasData &&
         storage.relation(path.c_str(), ctx.outputPath.c_str()) != sectionCache::FileRelation::Different))
      return false;
  }
  if (!Storage.remove(ctx.outputPath.c_str())) return false;
  file = Storage.open(ctx.outputPath.c_str(), O_RDWR | O_CREAT | O_EXCL);
  slotUnavailable_ = !file;
  return static_cast<bool>(file);
}

void Section::discardBuildSlot(const std::string& path) {
  if (file) file.close();
  if (!Storage.remove(path.c_str())) LOG_ERR("SCT", "Could not remove uncommitted section slot");
}

bool Section::createSectionFile(const ReaderRenderSpec& spec, const std::function<void()>& popupFn) {
  // One-shot build: start, then lay out the whole section in a single pass.
  if (!startBuild(spec, popupFn)) {
    return false;
  }
  if (!buildSomeMore(0)) {  // 0 = build to completion
    return false;
  }
  return buildComplete_;
}

bool Section::startBuild(const ReaderRenderSpec& requestedSpec, const std::function<void()>& popupFn) {
  slotUnavailable_ = false;
  ReaderRenderSpec spec = requestedSpec;
  if (!epub->getCssGeneration(spec.cssGeneration)) return false;
  if (build_) {
    LOG_ERR("SCT", "startBuild called while a build is already active");
    return false;
  }
  // Reclaim rebuildable font caches before CSS and layout allocations.
  if (auto* fontCache = renderer.getFontCacheManager()) {
    fontCache->releaseSdFontCaches();
  }
  buildComplete_ = false;
  builtPageCount_ = 0;
  // Pages from a loaded partial stay readable (from filePath) while this build writes
  // to the other slot, so availability never drops below the partial's watermark.
  pageCount = partial_ ? partialPageCount_ : 0;

  const auto localPath = epub->getSpineItem(spineIndex).href;
  const auto htmlDir = epub->getCachePath() + "/html";
  const auto htmlPath = htmlDir + "/" + std::to_string(spineIndex) + ".html";
  const auto tmpHtmlPath = htmlDir + "/.tmp_" + std::to_string(spineIndex) + ".html";

  // Create cache directory if it doesn't exist
  {
    const auto sectionsDir = epub->getCachePath() + "/sections";
    Storage.mkdir(sectionsDir.c_str());
  }

  // Reuse the previously unzipped HTML if we already have it. The unzipped HTML is keyed only on the
  // book (it lives in the per-book cache dir), not on render settings, so it survives the invalidation
  // that wipes the layout (.bin) caches when font/margin/orientation change -- rebuilds then skip zip
  // inflation entirely. It's promoted by an atomic rename as soon as the inflate succeeds (below), so
  // even a window-only giant spine -- whose .bin never finalizes -- still caches its HTML, letting a
  // reopen skip the multi-second inflate. If htmlPath exists it is known-complete.
  const bool reusedHtml = Storage.exists(htmlPath.c_str());
  bool htmlCached = reusedHtml;
  if (reusedHtml) {
    LOG_DBG("SCT", "Reusing cached HTML %s", htmlPath.c_str());
  } else {
    Storage.mkdir(htmlDir.c_str());

    // Retry logic for SD card timing issues
    bool streamed = false;
    uint32_t fileSize = 0;
    for (int attempt = 0; attempt < 3 && !streamed; attempt++) {
      if (attempt > 0) {
        LOG_DBG("SCT", "Retrying stream (attempt %d)...", attempt + 1);
        delay(50);  // Brief delay before retry
      }

      // Remove any incomplete file from previous attempt before retrying
      if (Storage.exists(tmpHtmlPath.c_str())) {
        Storage.remove(tmpHtmlPath.c_str());
      }

      HalFile tmpHtml;
      if (!Storage.openFileForWrite("SCT", tmpHtmlPath, tmpHtml)) {
        continue;
      }
      // Larger chunks mean far fewer SD writes inflating the HTML; a 1KB chunk turned a 584KB
      // single-spine novel into ~570 tiny writes (multi-second). 8KB keeps the transient buffers
      // small while cutting the write count 8x.
      streamed = epub->readItemContentsToStream(localPath, tmpHtml, 8192);
      fileSize = tmpHtml.size();
      // Explicitly close() file before calling Storage.remove()
      tmpHtml.close();

      // If streaming failed, remove the incomplete file immediately
      if (!streamed && Storage.exists(tmpHtmlPath.c_str())) {
        Storage.remove(tmpHtmlPath.c_str());
        LOG_DBG("SCT", "Removed incomplete temp file after failed attempt");
      }
    }

    if (!streamed) {
      LOG_ERR("SCT", "Failed to stream item contents to temp file after retries");
      return false;
    }

    LOG_DBG("SCT", "Streamed temp HTML to %s (%d bytes)", tmpHtmlPath.c_str(), fileSize);

    // Promote to the persistent HTML cache immediately -- the inflate is complete and the bytes are
    // valid regardless of whether the layout build finishes, so reopening (even a window-only spine
    // that never finalizes its .bin) skips re-inflation. If the rename fails we just parse the temp.
    if (Storage.rename(tmpHtmlPath.c_str(), htmlPath.c_str())) {
      htmlCached = true;
    } else {
      LOG_DBG("SCT", "Failed to promote HTML cache; parsing from temp");
    }
  }

  auto ctx = makeUniqueNoThrow<BuildContext>();
  if (!ctx || !openBuildSlot(*ctx, spec)) {
    LOG_ERR("SCT", "Could not start section output");
    if (!htmlCached) Storage.remove(tmpHtmlPath.c_str());
    return false;
  }
  // The incomplete-version sentinel remains until all pages and tables sync.
  if (!writeSectionFileHeader(spec)) {
    LOG_ERR("SCT", "Failed to write section header");
    discardBuildSlot(ctx->outputPath);
    if (!htmlCached) Storage.remove(tmpHtmlPath.c_str());
    return false;
  }
  // htmlCached == "htmlPath is the live cache" (reused, or just promoted). finalizeBuild/abandonBuild
  // then leave the cached HTML alone; only an un-promoted temp (rename failed) is theirs to clean up.
  ctx->sectionFontId = spec.fontId;
  ctx->reusedHtml = htmlCached;
  ctx->htmlPath = htmlPath;
  ctx->tmpHtmlPath = tmpHtmlPath;
  ctx->parsePath = htmlCached ? htmlPath : tmpHtmlPath;

  // Derive the content base directory and image cache path prefix for the parser
  const size_t lastSlash = localPath.find_last_of('/');
  ctx->contentBase = (lastSlash != std::string::npos) ? localPath.substr(0, lastSlash + 1) : "";
  ctx->imageBasePath = epub->getCachePath() + "/img_" + std::to_string(spineIndex) + "_";

  if (spec.embeddedStyle &&
      std::any_of(spec.cssGeneration.begin(), spec.cssGeneration.end(), [](uint8_t value) { return value != 0; })) {
    ctx->cssParser = epub->getCssParser();
    if (ctx->cssParser) {
      // Do not hydrate one generation and stamp another if a concurrent
      // cache clear or CSS publication occurs between the two reads.
      HalStorage::ExclusiveStorage cssLock;
      const CssParser::CacheLoadResult cacheResult = ctx->cssParser->loadFromCache();
      if (cacheResult == CssParser::CacheLoadResult::LowMemory) {
        LOG_ERR("SCT", "Insufficient heap to hydrate CSS; section build deferred");
        ctx->cssParser->clear();
        discardBuildSlot(ctx->outputPath);
        if (!ctx->reusedHtml) Storage.remove(ctx->tmpHtmlPath.c_str());
        return false;
      }
      if (cacheResult == CssParser::CacheLoadResult::Invalid ||
          cacheResult == CssParser::CacheLoadResult::Unavailable) {
        LOG_ERR("SCT", "Failed to load checked CSS from cache; section build deferred");
        ctx->cssParser->clear();
        discardBuildSlot(ctx->outputPath);
        if (!ctx->reusedHtml) Storage.remove(ctx->tmpHtmlPath.c_str());
        return false;
      }
      CssParser::CacheGeneration currentGeneration{};
      if (!ctx->cssParser->getValidatedGeneration(currentGeneration) || currentGeneration != spec.cssGeneration) {
        LOG_ERR("SCT", "CSS changed while starting section build");
        ctx->cssParser->clear();
        discardBuildSlot(ctx->outputPath);
        if (!ctx->reusedHtml) Storage.remove(ctx->tmpHtmlPath.c_str());
        return false;
      }
    }
  }

  // Collect TOC anchors for this spine so the parser can insert page breaks at chapter boundaries
  std::vector<std::string> tocAnchors;
  const int startTocIndex = epub->getTocIndexForSpineIndex(spineIndex);
  if (startTocIndex >= 0) {
    for (int i = startTocIndex; i < epub->getTocItemsCount(); i++) {
      auto entry = epub->getTocItem(i);
      if (entry.spineIndex != spineIndex) break;
      if (!entry.anchor.empty()) {
        tocAnchors.push_back(std::move(entry.anchor));
      }
    }
  }

  // The parser stores the path/contentBase/imageBasePath by reference, so they must
  // live in the BuildContext (which outlives the parser). The page-complete callback
  // captures the BuildContext pointer to append to its in-RAM LUT; build_ owns the
  // context for the parser's whole lifetime.
  BuildContext* ctxPtr = ctx.get();
  ctx->parser = makeUniqueNoThrow<ChapterHtmlSlimParser>(
      epub, ctxPtr->parsePath, renderer, spec.fontId, spec.lineCompression, spec.extraParagraphSpacing,
      spec.paragraphAlignment, spec.viewportWidth, spec.viewportHeight, spec.hyphenationEnabled,
      spec.focusReadingEnabled,
      [this, ctxPtr](std::unique_ptr<Page> page, const uint16_t paragraphIndex, const uint16_t listItemIndex,
                     const uint32_t visibleTextOffset) {
        if (ctxPtr->outputFailed) return;
        ctxPtr->outputFailed = !onPageComplete(*ctxPtr, *page, paragraphIndex, listItemIndex, visibleTextOffset);
      },
      spec.embeddedStyle, ctxPtr->contentBase, ctxPtr->imageBasePath, spec.imageRendering, std::move(tocAnchors),
      popupFn, ctxPtr->cssParser);
  if (!ctx->parser) {
    LOG_ERR("SCT", "OOM: ChapterHtmlSlimParser");
    if (ctx->cssParser) ctx->cssParser->clear();
    discardBuildSlot(ctx->outputPath);
    if (!reusedHtml) Storage.remove(tmpHtmlPath.c_str());
    return false;
  }

  ctx->parser->setTextSpacing(spec.characterSpacing, spec.wordSpacingPercent);
  ctx->parser->setParagraphIndentSpaces(spec.paragraphIndentSpaces);
  Hyphenator::setPreferredLanguage(epub->getLanguage());
  build_ = std::move(ctx);

  if (!build_->parser->beginParse()) {
    LOG_ERR("SCT", "Failed to begin parse");
    abandonBuild(/*discardPartial=*/false);
    return false;
  }
  build_->totalBytes = build_->parser->parseTotalBytes();
  return true;
}

bool Section::buildSomeMore(const int maxPages, bool (*yieldNow)(const void*), const void* context) {
  if (!build_ || !build_->parser) {
    LOG_ERR("SCT", "buildSomeMore with no active build");
    return false;
  }
  if (build_->parseComplete) {
    return (yieldNow && yieldNow(context)) || finalizeBuild();
  }
  // Pace on pages laid out by THIS build, not pageCount: during a rebuild over a partial,
  // pageCount stays pinned at the partial's watermark until the build passes it, which
  // would otherwise turn one "small" chunk into a blocking rebuild of the whole watermark.
  const int startCount = builtPageCount_;
  for (;;) {
    ChapterHtmlSlimParser::ParseStatus status;
    {
      const GfxRenderer::ShapedSectionScope scope(renderer, build_->shapedFaces);
      status = build_->parser->parseStep();
    }
    if (build_->outputFailed) {
      abandonBuild(/*discardPartial=*/false);
      return false;
    }
    if (status == ChapterHtmlSlimParser::ParseStatus::Error) {
      LOG_ERR("SCT", "Parse error during incremental build");
      abandonBuild(/*discardPartial=*/!build_->parser->hadLayoutOom());
      return false;
    }
    if (status == ChapterHtmlSlimParser::ParseStatus::Done) {
      if (!yieldNow || !yieldNow(context)) return finalizeBuild();
      build_->parseComplete = true;
      build_->bytesConsumed = build_->parser->parseBytesConsumed();
      return true;
    }
    // ParseStatus::More: yield once we've laid out the requested number of pages, or as soon
    // as the caller has something more urgent to do.
    if ((maxPages > 0 && (builtPageCount_ - startCount) >= maxPages) || (yieldNow && yieldNow(context))) {
      build_->bytesConsumed = build_->parser->parseBytesConsumed();
      return true;
    }
  }
}

bool Section::hasHtmlCache() const {
  const std::string htmlPath = epub->getCachePath() + "/html/" + std::to_string(spineIndex) + ".html";
  return Storage.exists(htmlPath.c_str());
}

std::optional<uint16_t> Section::findAnchorDuringBuild(std::string_view anchor) const {
  if (!build_ || !build_->parser) return std::nullopt;
  for (const auto& [key, page] : build_->parser->getAnchors()) {
    if (key == anchor) return page;
  }
  return std::nullopt;
}

sectionCache::AnchorResult Section::findAnchor(const std::string& anchor) const {
  if (const auto page = findAnchorDuringBuild(anchor)) {
    return {sectionCache::AnchorStatus::Found, *page};
  }
  // A partial map covers only anchors reached before its watermark.
  return getPageForAnchor(anchor);
}

int Section::getTocIndexForPage(const int page, bool* fallbackAnchorAhead) const {
  if (fallbackAnchorAhead) *fallbackAnchorAhead = false;
  if (epub->getTocItemsCount() == 0) return -1;
  int selected = epub->getTocIndexForSpineIndex(spineIndex);
  const int fallback = selected;
  int latestPage = -1;
  struct TocAnchor {
    size_t hash;
    int index;
  };
  // Bound scratch space to 512 bytes on C3; anchor text stays in the existing caches.
  constexpr size_t BATCH_SIZE = 64;
  std::unique_ptr<TocAnchor[]> targets;
  HalFile anchorFile;
  uint16_t anchorCount = 0;
  uint16_t anchorPages = 0;
  uint32_t anchorEnd = 0;
  std::optional<serialization::BufferedFileReader> anchorReader;
  uint32_t anchorStart = 0;
  char smallAnchor[64];
  std::unique_ptr<char[]> largeAnchor;
  size_t largeCapacity = 0;
  size_t maxAnchorLength = 0;
  size_t count = 0;
  bool diskValid = true;
  bool mapComplete = true;
  bool foundFutureFallback = false;
  const auto considerAnchor = [&](std::string_view anchor, const uint16_t anchorPage, const bool fromDisk) {
    const size_t hash = std::hash<std::string_view>{}(anchor);
    for (size_t i = 0; i < count; ++i) {
      if (targets[i].hash != hash || epub->getTocItem(targets[i].index).anchor != anchor) continue;
      const int resolvedPage = fromDisk ? findAnchorDuringBuild(anchor).value_or(anchorPage) : anchorPage;
      if (fallbackAnchorAhead && fromDisk && targets[i].index == fallback && resolvedPage > page)
        foundFutureFallback = true;
      if (resolvedPage <= page &&
          (resolvedPage > latestPage || (resolvedPage == latestPage && targets[i].index > selected))) {
        selected = targets[i].index;
        latestPage = resolvedPage;
      }
    }
  };
  const auto resolveBatch = [&]() {
    if (build_ && build_->parser) {
      for (const auto& [anchor, anchorPage] : build_->parser->getAnchors()) {
        considerAnchor(anchor, anchorPage, false);
      }
    }
    if (anchorReader && diskValid) {
      diskValid = anchorReader->seek(anchorStart);
      for (uint16_t i = 0; diskValid && i < anchorCount; ++i) {
        uint32_t length;
        if (anchorReader->position() > anchorEnd || anchorEnd - anchorReader->position() < sizeof(length) ||
            anchorReader->read(&length, sizeof(length)) != sizeof(length)) {
          diskValid = false;
          break;
        }
        const size_t pos = anchorReader->position();
        if (pos > anchorEnd || anchorEnd - pos < sizeof(uint16_t) || length > anchorEnd - pos - sizeof(uint16_t)) {
          diskValid = false;
          break;
        }
        char* key = smallAnchor;
        if (length > maxAnchorLength) {
          diskValid = anchorReader->seek(pos + length);
          key = nullptr;
        } else {
          if (length > sizeof(smallAnchor)) {
            if (length > largeCapacity) {
              largeAnchor.reset();
              largeCapacity = 0;
              largeAnchor = makeUniqueNoThrow<char[]>(length);
              if (!largeAnchor) {
                LOG_ERR("SCT", "OOM: TOC anchor lookup (%u bytes)", length);
                diskValid = false;
                break;
              }
              largeCapacity = length;
            }
            key = largeAnchor.get();
          }
          diskValid = anchorReader->read(key, length) == length;
        }
        uint16_t anchorPage;
        if (!diskValid || anchorReader->read(&anchorPage, sizeof(anchorPage)) != sizeof(anchorPage)) {
          diskValid = false;
          break;
        }
        if (key && anchorPage < anchorPages) considerAnchor(std::string_view(key, length), anchorPage, true);
      }
      if (fallbackAnchorAhead && diskValid && anchorReader->position() != anchorEnd) mapComplete = false;
      if (!diskValid) LOG_ERR("SCT", "Failed to read TOC anchor map");
    }
    count = 0;
    maxAnchorLength = 0;
  };
  const int first = std::max(0, selected);
  for (int i = first; i < epub->getTocItemsCount(); ++i) {
    const auto item = epub->getTocItem(i);
    if (item.spineIndex != spineIndex) continue;
    if (item.anchor.empty()) {
      if (page >= 0 && latestPage <= 0) {
        selected = i;
        latestPage = 0;
      }
    } else {
      if (!targets) {
        targets = makeUniqueNoThrow<TocAnchor[]>(BATCH_SIZE);
        if (!targets) {
          LOG_ERR("SCT", "OOM: TOC anchor lookup");
          return fallback;
        }
        if (openAnchorMap(anchorFile, anchorCount, anchorEnd, anchorPages)) {
          anchorStart = anchorFile.position();
          // Reuse one 1 KB buffer across batches and interleaved TOC metadata reads.
          anchorReader.emplace(anchorFile, 1024);
        }
      }
      targets[count++] = {std::hash<std::string_view>{}(item.anchor), i};
      maxAnchorLength = std::max(maxAnchorLength, item.anchor.size());
      if (count == BATCH_SIZE) resolveBatch();
    }
  }
  if (count > 0) resolveBatch();
  // A live rebuild can still be replacing the old map's page numbers.
  if (fallbackAnchorAhead && !build_ && anchorReader && diskValid && mapComplete && page >= 0 && page < anchorPages &&
      latestPage < 0 && selected == fallback && foundFutureFallback)
    *fallbackAnchorAhead = true;
  return selected;
}

uint16_t Section::estimatedTotalPages() const {
  // Extrapolation from a suspended session's watermark trailer. A static snapshot, so no EMA
  // damping is needed. Also the best guess while a rebuild is running but hasn't laid out
  // enough pages yet to extrapolate from its own progress.
  const auto partialEstimate = [this]() -> uint16_t {
    if (!partial_ || partialBytesConsumed_ == 0 || partialTotalBytes_ <= partialBytesConsumed_) {
      return pageCount;
    }
    const uint64_t est = static_cast<uint64_t>(partialPageCount_) * partialTotalBytes_ / partialBytesConsumed_;
    if (est <= pageCount) return pageCount;
    return est > 60000 ? 60000 : static_cast<uint16_t>(est);
  };

  if (!build_) {
    return partial_ ? partialEstimate() : pageCount;  // partial -> extrapolate, finalized -> exact
  }
  const uint32_t consumed = build_->bytesConsumed;
  const uint32_t total = build_->totalBytes;
  if (builtPageCount_ == 0 || consumed == 0 || total <= consumed) return partialEstimate();

  // Raw extrapolation: scale the pages built so far by the fraction of HTML still unparsed. This
  // re-derives from a growing, non-uniform sample, so it jitters up and down as the build crosses
  // dense vs sparse regions of the chapter.
  const uint64_t raw = static_cast<uint64_t>(builtPageCount_) * total / consumed;

  // Damp that jitter with an exponential moving average. Step it once per build advance (keyed on
  // bytesConsumed) rather than per status-bar redraw, so the smoothing rate doesn't depend on how
  // often we repaint. As the build nears the end, consumed -> total and raw -> the built count, so
  // the average settles onto the true count (and finalizeBuild then returns the exact pageCount).
  constexpr float ALPHA = 0.25f;  // weight of each new sample; lower = steadier but slower to settle
  if (build_->smoothedEstimate <= 0) {
    build_->smoothedEstimate = static_cast<float>(raw);  // seed on the first estimate
  } else if (consumed != build_->smoothedAtConsumed) {
    build_->smoothedEstimate += ALPHA * (static_cast<float>(raw) - build_->smoothedEstimate);
  }
  build_->smoothedAtConsumed = consumed;

  const uint64_t est = static_cast<uint64_t>(build_->smoothedEstimate + 0.5f);
  if (est <= pageCount) return pageCount;  // never fewer than the pages already available
  return est > 60000 ? 60000 : static_cast<uint16_t>(est);
}

// Write the LUTs and anchor map into the build slot and sync the patched header
// before stamping `version`. The previously published slot remains readable. For SECTION_FILE_PARTIAL_VERSION a
// watermark trailer (bytesConsumed, totalBytes) is appended after the li LUT so a later open can estimate the total
// page count. The parser must still be alive (anchors are read from it). On failure only the build slot is removed.
bool Section::commitBuildFile(const uint8_t version, const uint32_t bytesConsumed, const uint32_t totalBytes) {
  const bool asPartial = (version == SECTION_FILE_PARTIAL_VERSION);

  const auto failCommit = [this]() {
    discardBuildSlot(build_->outputPath);
    return false;
  };

  const uint32_t lutOffset = file.position();
  if (!sectionCache::writeTable<uint32_t>(file, build_->lut, [](const auto& entry) { return entry.fileOffset; })) {
    LOG_ERR("SCT", "Failed to write page offsets");
    return failCommit();
  }

  // Write anchor-to-page map for fragment navigation (e.g. footnote targets). For a
  // partial, skip anchors that landed on the incomplete trailing page the suspend drops.
  const uint32_t anchorMapOffset = file.position();
  const auto& anchors = build_->parser->getAnchors();
  uint16_t anchorCount = 0;
  for (const auto& [anchor, page] : anchors) {
    if (!asPartial || page < builtPageCount_) anchorCount++;
  }
  if (!serialization::tryWritePod(file, anchorCount)) {
    LOG_ERR("SCT", "Failed to write anchor count");
    return failCommit();
  }
  for (const auto& [anchor, page] : anchors) {
    if (asPartial && page >= builtPageCount_) continue;
    if (!serialization::tryWriteString(file, anchor) || !serialization::tryWritePod(file, page)) {
      LOG_ERR("SCT", "Failed to write anchor map");
      return failCommit();
    }
  }

  const uint32_t paragraphLutOffset = file.position();
  if (!serialization::tryWritePod(file, static_cast<uint16_t>(build_->lut.size())) ||
      !sectionCache::writeTable<uint16_t>(file, build_->lut, [](const auto& entry) { return entry.paragraphIndex; })) {
    LOG_ERR("SCT", "Failed to write paragraph lookup");
    return failCommit();
  }

  const uint32_t liLutFileOffset = static_cast<uint32_t>(file.position());
  if (!sectionCache::writeTable<uint16_t>(file, build_->lut, [](const auto& entry) { return entry.listItemIndex; })) {
    LOG_ERR("SCT", "Failed to write list-item lookup");
    return failCommit();
  }

  const uint32_t visibleLutFileOffset = static_cast<uint32_t>(file.position());
  if (!sectionCache::writeTable<uint32_t>(file, build_->lut,
                                          [](const auto& entry) { return entry.visibleTextOffset; })) {
    LOG_ERR("SCT", "Failed to write visible-text lookup");
    return failCommit();
  }

  // Partial caches store the parse watermark after the visible-offset table.
  if (asPartial &&
      (!serialization::tryWritePod(file, bytesConsumed) || !serialization::tryWritePod(file, totalBytes))) {
    LOG_ERR("SCT", "Failed to write section watermark");
    return failCommit();
  }

  const auto resolveFace = [](void* context, int32_t fontId, uint8_t style, shapedFontIdentity::Digest& digest) {
    return static_cast<GfxRenderer*>(context)->prepareShapedFace(fontId, style, digest);
  };
  if (!sectionCache::writeShapedManifest(file, build_->shapedFaces, resolveFace, &renderer)) {
    LOG_ERR("SCT", "Could not verify or write shaped face identities");
    return failCommit();
  }

  // Write the version last so an interrupted header patch remains incomplete.
  if (!file.seek(HEADER_SIZE - sizeof(uint32_t) * 5 - sizeof(builtPageCount_)) ||
      !serialization::tryWritePod(file, builtPageCount_) || !serialization::tryWritePod(file, lutOffset) ||
      !serialization::tryWritePod(file, anchorMapOffset) || !serialization::tryWritePod(file, paragraphLutOffset) ||
      !serialization::tryWritePod(file, liLutFileOffset) || !serialization::tryWritePod(file, visibleLutFileOffset)) {
    LOG_ERR("SCT", "Failed to commit section header");
    return failCommit();
  }
  if (!sectionCache::stampSectionSlot(file, version)) {
    LOG_ERR("SCT", "Failed to publish section slot");
    return failCommit();
  }

  if (filePath != build_->outputPath) {
    filePath.swap(build_->outputPath);
    alternateSelected_ = !alternateSelected_;
    // Keep the other committed slot. Reuse is checked on the next build,
    // after proving it is ours and not cross-linked to a recovery layout.
  }
  hasPublishedCache_ = true;
  hasShapedManifest_ = build_->shapedFaces.size() != 0;
  return true;
}

bool Section::finalizeBuild() {
  // Flush the trailing page (emits the last page via the completePageFn into the LUT).
  // A false return means layout dropped content (OOM); committing would persist a
  // section cache with holes in the text, so abandon the build instead.
  bool finished;
  {
    const GfxRenderer::ShapedSectionScope scope(renderer, build_->shapedFaces);
    finished = build_->parser->finishParse();
  }
  if (!finished || build_->outputFailed) {
    LOG_ERR("SCT", "Parse finalize failed; abandoning section build");
    abandonBuild(/*discardPartial=*/!build_->outputFailed && !build_->parser->hadLayoutOom());
    return false;
  }

  if (!build_->reusedHtml) {
    // Parse succeeded: promote the freshly unzipped HTML to the persistent cache so future
    // rebuilds skip zip inflation. If promotion fails, drop the temp -- the build still succeeded.
    if (!Storage.rename(build_->tmpHtmlPath.c_str(), build_->htmlPath.c_str())) {
      LOG_DBG("SCT", "Failed to promote HTML cache, removing temp");
      Storage.remove(build_->tmpHtmlPath.c_str());
    }
  }

  const bool committed = commitBuildFile(SECTION_FILE_VERSION, 0, 0);
  if (build_->cssParser) build_->cssParser->clear();
  build_.reset();
  if (!committed) {
    pageCount = partial_ ? partialPageCount_ : 0;
    builtPageCount_ = 0;
    return false;
  }
  buildComplete_ = true;
  partial_ = false;
  partialPageCount_ = 0;
  pageCount = builtPageCount_;
  return true;
}

void Section::suspendBuild() {
  if (!build_) return;

  // Only worth persisting if this build produced pages a pre-existing partial doesn't
  // already cover; otherwise keep the older (bigger) partial and just drop the tmp.
  const bool worthKeeping = builtPageCount_ > 0 && (!partial_ || builtPageCount_ > partialPageCount_);

  bool committed = false;
  if (worthKeeping) {
    // Capture the parse watermark and commit before tearing the parser down (the anchor
    // map is read from it). The incomplete trailing page is intentionally not flushed:
    // only fully laid-out pages are persisted, and the rebuild re-derives the rest.
    const uint32_t consumed = static_cast<uint32_t>(build_->parser->parseBytesConsumed());
    committed = commitBuildFile(SECTION_FILE_PARTIAL_VERSION, consumed, build_->totalBytes);
    if (committed) {
      partial_ = true;
      partialPageCount_ = builtPageCount_;
      partialBytesConsumed_ = consumed;
      partialTotalBytes_ = build_->totalBytes;
      LOG_INF("SCT", "Suspended build: %u pages persisted", builtPageCount_);
    }
  }

  if (build_->parser) build_->parser->abortParse();
  if (build_->cssParser) build_->cssParser->clear();
  if (!committed && file) {
    discardBuildSlot(build_->outputPath);
  }
  if (!build_->reusedHtml && Storage.exists(build_->tmpHtmlPath.c_str())) {
    Storage.remove(build_->tmpHtmlPath.c_str());
  }
  build_.reset();
  buildComplete_ = false;
  pageCount = partial_ ? partialPageCount_ : 0;
  builtPageCount_ = 0;
}

void Section::abandonBuild(const bool discardPartial) {
  if (!build_) return;
  if (build_->parser) build_->parser->abortParse();
  if (build_->cssParser) build_->cssParser->clear();
  if (file) {
    discardBuildSlot(build_->outputPath);
  }
  // Keep the old partial when setup or transient layout allocation fails.
  if (discardPartial && partial_ && Storage.remove(filePath.c_str())) hasPublishedCache_ = false;
  if (!build_->reusedHtml && Storage.exists(build_->tmpHtmlPath.c_str())) {
    Storage.remove(build_->tmpHtmlPath.c_str());
  }
  build_.reset();
  buildComplete_ = false;
  if (discardPartial) {
    partial_ = false;
    partialPageCount_ = 0;
  }
  pageCount = partial_ ? partialPageCount_ : 0;
  builtPageCount_ = 0;
}

void Section::stopBuildAfterReadFailure() {
  if (!build_) return;
  if (build_->parser) build_->parser->abortParse();
  if (build_->cssParser) build_->cssParser->clear();
  if (file) file.close();
  // Leave both files on disk. In particular, do not replace an older partial
  // with an in-progress build whose read or write cursor could not be checked.
  build_.reset();
  buildComplete_ = false;
  pageCount = partial_ ? partialPageCount_ : 0;
  builtPageCount_ = 0;
}

std::unique_ptr<Page> Section::loadPageDuringBuild(const int page) {
  if (!build_ || page < 0 || page >= static_cast<int>(build_->lut.size()) || !file) {
    return nullptr;
  }
  const uint32_t pos = build_->lut[page].fileOffset;
  if (pos == 0) {
    return nullptr;
  }
  // The .bin is open O_RDWR for the build. Read the already-written page, then restore
  // the write cursor so the next onPageComplete keeps appending where it left off.
  const uint32_t writePos = file.position();
  if (!file.seek(pos)) return nullptr;
  auto p = Page::deserialize(file, epub->getCachePath());
  if (!file.seek(writePos)) return nullptr;
  if (p) {
    p->visibleTextOffset = build_->lut[page].visibleTextOffset;
    p->fromSectionBuild = true;
  }
  return p;
}

// Read a page from the committed file at filePath (finalized section or partial from a
// previous session). Uses a local handle so it is safe while a build holds the member
// `file` open on its own slot.
std::unique_ptr<Page> Section::loadPageAt(const std::string& path, const int page, bool legacy) const {
  HalFile f;
  if (!Storage.openFileForRead("SCT", path, f)) {
    return nullptr;
  }

  uint32_t visibleTextOffset = 0;
  if (!sectionCache::seekToPage(f, static_cast<uint32_t>(page), visibleTextOffset,
                                legacy ? sectionCache::LEGACY_HEADER_SIZE : HEADER_SIZE))
    return nullptr;
  auto p = Page::deserialize(f, epub->getCachePath());
  if (p) {
    p->visibleTextOffset = visibleTextOffset;
  }
  return p;
  // No f.close() needed -- DESTRUCTOR_CLOSES_FILE=1 handles it at scope exit
}

std::unique_ptr<Page> Section::loadPage(const int page) {
#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
  HalPerformanceTrace::StageScope performanceStage(HalPerformanceTrace::Io::PageLoad);
#endif
  if (page < 0) {
    return nullptr;
  }
  if (build_ && page < static_cast<int>(build_->lut.size())) {
    auto result = loadPageDuringBuild(page);
    if (!result) stopBuildAfterReadFailure();
    return result;
  }
  // Not (yet) in the active build: serve from the file on disk -- a finalized section,
  // or a partial from a previous session whose pages the rebuild hasn't reached again.
  const int onDisk = partial_ ? partialPageCount_ : (build_ ? 0 : pageCount);
  if (page >= onDisk) {
    return nullptr;
  }
  auto result = loadPageAt(filePath, page);
  if (!result) stopBuildAfterReadFailure();
  return result;
}

std::unique_ptr<Page> Section::loadOldLayoutPage(const ReaderRenderSpec& spec, int page) const {
  if (page < 0 || hasUnresolvedBuildFile()) return nullptr;
  using sectionCache::LoadResult;
  const std::string legacyPath = epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ".bin";
  const std::string peerPath = epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ALTERNATE_SUFFIX;
  const auto known = inspectSlot(legacyPath, spec, true, true, true, true);
  const auto peer = inspectSlot(peerPath, spec, true, true, true, true);
  if (known.result == LoadResult::Unavailable || peer.result == LoadResult::Unavailable) return nullptr;
  // An old page-number position does not identify its layout. If both
  // slots survived publication, never guess which layout owned that page.
  if (known.result == LoadResult::Loaded && peer.result == LoadResult::Loaded) return nullptr;
  if (known.result == LoadResult::Loaded && page < known.header.pageCount) return loadPageAt(legacyPath, page, true);
  if (peer.result == LoadResult::Loaded && page < peer.header.pageCount) return loadPageAt(peerPath, page, true);
  return nullptr;
}

std::optional<PageRecoveryPosition> Section::loadOldShapedPosition(const ReaderRenderSpec& spec, int page) const {
  if (page < 0) return std::nullopt;
  HalStorage::ExclusiveStorage lock;
  if (hasUnresolvedBuildFile()) return std::nullopt;
  // Source-font identity is irrelevant for position extraction. Still check
  // the complete manifest structure and every file read before using a page.
  const std::string legacy = epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ".bin";
  const std::string paths[] = {
      primarySlotPath(),
      primarySlotPath().substr(0, primarySlotPath().size() - (sizeof(".bin") - 1)) + ALTERNATE_SUFFIX, legacy,
      legacy.substr(0, legacy.size() - (sizeof(".bin") - 1)) + ALTERNATE_SUFFIX};
  SlotInspection checked[4];
  sectionCache::RecoverySlot choices[4];
  for (size_t i = 0; i < 4; ++i) {
    checked[i] = inspectSlot(paths[i], spec, true, true, true, i >= 2, inspectManifestForRecovery);
    choices[i] = {checked[i].result, checked[i].present, checked[i].hasData};
  }
  const int selected = sectionCache::unambiguousRecoverySlot(choices, 4);
  if (selected < 0 || checked[selected].header.manifestLength == 0 ||
      (checked[selected].header.version != SECTION_FILE_VERSION &&
       checked[selected].header.version != SECTION_FILE_PARTIAL_VERSION) ||
      page >= checked[selected].header.pageCount)
    return std::nullopt;
  HalFile f;
  if (!Storage.openFileForRead("SCT", paths[selected], f)) return std::nullopt;
  uint32_t visibleTextOffset = 0;
  if (!sectionCache::seekToPage(f, static_cast<uint32_t>(page), visibleTextOffset, HEADER_SIZE)) return std::nullopt;
  return Page::deserializeRecoveryPosition(f, epub->getCachePath(), visibleTextOffset);
}

bool Section::hasUnresolvedBuildFile() const {
  const auto primary = primarySlotPath();
  const auto backup = makeSectionBackupPath(primary);
  SectionReplacementStorage storage;
  const auto temporary = primary + ".part";
  if (!backup || (!storage.definitelyAbsentBoth(backup.get(), temporary.c_str()) &&
                  (!storage.definitelyAbsent(backup.get()) || !storage.definitelyAbsent(temporary.c_str()))))
    return true;
  const std::string legacy = epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ".bin";
  const auto legacyBackup = makeSectionBackupPath(legacy);
  const auto legacyTemporary = legacy + ".part";
  return !legacyBackup ||
         (!storage.definitelyAbsentBoth(legacyBackup.get(), legacyTemporary.c_str()) &&
          (!storage.definitelyAbsent(legacyBackup.get()) || !storage.definitelyAbsent(legacyTemporary.c_str())));
}

bool Section::isSectionDefinitelyAbsent() const {
  const auto noPublishedLayout = [](const std::string& path) {
    auto candidate = Storage.open(path.c_str(), O_RDONLY);
    if (!candidate) {
      return section_path::definitelyAbsent(
          path, [](const std::string& candidatePath) { return Storage.isPathDefinitelyAbsent(candidatePath); });
    }
    if (candidate.isDirectory()) return false;
    uint8_t version = 0;
    const bool incomplete = candidate.size() == 0 || (candidate.read(&version, sizeof(version)) == sizeof(version) &&
                                                      version == SECTION_FILE_INCOMPLETE_VERSION);
    return candidate.close() && incomplete;
  };
  const std::string legacyPath = epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ".bin";
  const std::string legacyPeer = epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ALTERNATE_SUFFIX;
  const std::string primary = primarySlotPath();
  const std::string modernPeer = primary.substr(0, primary.size() - (sizeof(".bin") - 1)) + ALTERNATE_SUFFIX;
  return noPublishedLayout(primary) && noPublishedLayout(modernPeer) && noPublishedLayout(legacyPath) &&
         noPublishedLayout(legacyPeer);
}

std::string Section::getTextFromSectionFile() {
  std::string fullText;
  auto p = loadPage(currentPage);
  if (p) {
    for (const auto& el : p->elements) {
      if (el->getTag() == TAG_PageLine) {
        const auto& line = static_cast<const PageLine&>(*el);
        if (line.getBlock()) {
          const auto& block = *line.getBlock();
          for (uint16_t i = 0; i < block.wordCount(); i++) {
            if (!fullText.empty()) fullText += " ";
            fullText += block.wordText(i);
          }
        }
      }
    }
  }
  return fullText;
}

std::optional<uint16_t> Section::getCachedPageCount() const {
  // A partial's page count is only the build watermark.
  if (!hasPublishedCache_ || partial_ || build_) return std::nullopt;
  return pageCount;
}

bool Section::validateShapedLookup(HalFile& f) const {
  if (!hasShapedManifest_) return true;
  sectionCache::VisibleTextHeader header;
  return sectionCache::readVisibleTextHeader(f, SECTION_FILE_VERSION, SECTION_FILE_PARTIAL_VERSION, header,
                                             validateManifestForSelection, &renderer) &&
         f.seek(0);
}

bool Section::openAnchorMap(HalFile& f, uint16_t& count, uint32_t& mapEnd, uint16_t& mapPages) const {
  if (!hasPublishedCache_ || (build_ && !partial_)) return false;
  if (!Storage.openFileForRead("SCT", filePath, f) || !validateShapedLookup(f)) return false;
  const size_t fileSize = f.size();
  uint8_t header[HEADER_SIZE];
  if (fileSize < HEADER_SIZE || f.read(header, sizeof(header)) != static_cast<int>(sizeof(header)) ||
      (header[0] != SECTION_FILE_VERSION && header[0] != SECTION_FILE_PARTIAL_VERSION))
    return false;
  uint32_t mapStart;
  std::memcpy(&mapPages, header + HEADER_SIZE - sizeof(uint32_t) * 5 - sizeof(uint16_t), sizeof(mapPages));
  std::memcpy(&mapStart, header + HEADER_SIZE - sizeof(uint32_t) * 4, sizeof(mapStart));
  std::memcpy(&mapEnd, header + HEADER_SIZE - sizeof(uint32_t) * 3, sizeof(mapEnd));
  if (mapStart < HEADER_SIZE || mapEnd > fileSize || mapStart > mapEnd || mapEnd - mapStart < sizeof(count) ||
      !f.seek(mapStart) || f.read(&count, sizeof(count)) != static_cast<int>(sizeof(count)))
    return false;
  return true;
}

sectionCache::AnchorResult Section::getPageForAnchor(const std::string& anchor) const {
  HalFile f;
  uint16_t count, mapPages;
  uint32_t mapEnd;
  if (!openAnchorMap(f, count, mapEnd, mapPages)) return {sectionCache::AnchorStatus::Unavailable};
  return sectionCache::findAnchorInMap(f, mapEnd, count, mapPages, anchor);
}

std::optional<uint16_t> Section::getPageForParagraphIndex(const uint16_t pIndex, bool* readFailure) const {
  if (readFailure) *readFailure = false;
  if (!hasPublishedCache_ || (build_ && !partial_)) return std::nullopt;
  const auto fail = [&]() -> std::optional<uint16_t> {
    if (readFailure) *readFailure = true;
    return std::nullopt;
  };
  HalFile f;
  if (!Storage.openFileForRead("SCT", filePath, f) || !validateShapedLookup(f)) return fail();
  const uint32_t fileSize = f.size();
  uint32_t offset = 0;
  if (!f.seek(HEADER_SIZE - sizeof(uint32_t) * 3) || !serialization::tryReadPod(f, offset) || offset == 0 ||
      offset >= fileSize || !f.seek(offset))
    return fail();
  uint16_t count = 0;
  if (!serialization::tryReadPod(f, count)) return fail();
  if (!count) return std::nullopt;
  if (static_cast<uint64_t>(offset) + sizeof(count) + static_cast<uint64_t>(count) * sizeof(uint16_t) > fileSize)
    return fail();
  uint16_t result = count - 1;
  for (uint16_t i = 0; i < count; ++i) {
    uint16_t index = 0;
    if (!serialization::tryReadPod(f, index)) return fail();
    if (index >= pIndex) {
      result = i;
      break;
    }
  }
  return result;
}

std::optional<uint16_t> Section::getParagraphIndexForPage(const uint16_t page, bool* readFailure) const {
  if (readFailure) *readFailure = false;
  if (!hasPublishedCache_ || (build_ && !partial_)) return std::nullopt;
  const auto fail = [&]() -> std::optional<uint16_t> {
    if (readFailure) *readFailure = true;
    return std::nullopt;
  };
  HalFile f;
  if (!Storage.openFileForRead("SCT", filePath, f) || !validateShapedLookup(f)) return fail();
  const uint32_t fileSize = f.size();
  uint32_t paragraphLutOffset = 0;
  if (!f.seek(HEADER_SIZE - sizeof(uint32_t) * 3) || !serialization::tryReadPod(f, paragraphLutOffset) ||
      paragraphLutOffset == 0 || paragraphLutOffset >= fileSize || !f.seek(paragraphLutOffset))
    return fail();
  uint16_t count = 0;
  if (!serialization::tryReadPod(f, count)) return fail();
  if (count == 0 || page >= count) return std::nullopt;
  const uint64_t entryEnd = static_cast<uint64_t>(paragraphLutOffset) + sizeof(uint16_t) +
                            (static_cast<uint64_t>(page) + 1) * sizeof(uint16_t);
  if (entryEnd > fileSize || !f.seek(paragraphLutOffset + sizeof(uint16_t) + page * sizeof(uint16_t))) return fail();
  uint16_t pIdx = 0;
  if (!serialization::tryReadPod(f, pIdx)) return fail();
  return pIdx;
}

std::optional<uint16_t> Section::getPageForListItemIndex(const uint16_t liIndex, bool* readFailure) const {
  if (readFailure) *readFailure = false;
  if (!hasPublishedCache_ || (build_ && !partial_)) return std::nullopt;
  const auto fail = [&]() -> std::optional<uint16_t> {
    if (readFailure) *readFailure = true;
    return std::nullopt;
  };
  HalFile f;
  if (!Storage.openFileForRead("SCT", filePath, f) || !validateShapedLookup(f)) return fail();
  const uint32_t fileSize = f.size();
  uint32_t liOffset = 0, paragraphOffset = 0;
  if (!f.seek(HEADER_SIZE - sizeof(uint32_t) * 2) || !serialization::tryReadPod(f, liOffset) ||
      !f.seek(HEADER_SIZE - sizeof(uint32_t) * 3) || !serialization::tryReadPod(f, paragraphOffset) || !liOffset ||
      liOffset >= fileSize || !paragraphOffset || paragraphOffset >= fileSize || !f.seek(paragraphOffset))
    return fail();
  uint16_t count = 0;
  if (!serialization::tryReadPod(f, count)) return fail();
  if (!count) return std::nullopt;
  if (static_cast<uint64_t>(liOffset) + static_cast<uint64_t>(count) * sizeof(uint16_t) > fileSize || !f.seek(liOffset))
    return fail();
  uint16_t result = count - 1;
  for (uint16_t i = 0; i < count; ++i) {
    uint16_t index = 0;
    if (!serialization::tryReadPod(f, index)) return fail();
    if (index >= liIndex) {
      result = i;
      break;
    }
  }
  return result;
}

std::optional<uint32_t> Section::getVisibleTextOffsetForPage(const uint16_t page, bool* readFailure) const {
  if (readFailure) *readFailure = false;
  if (build_ && page < build_->lut.size()) {
    return build_->lut[page].visibleTextOffset;
  }

  if (!hasPublishedCache_ || (build_ && !partial_)) return std::nullopt;
  HalFile f;
  if (!Storage.openFileForRead("SCT", filePath, f)) {
    if (readFailure) *readFailure = true;
    return std::nullopt;
  }
  uint32_t result;
  if (!sectionCache::readVisibleTextOffset(f, page, SECTION_FILE_VERSION, SECTION_FILE_PARTIAL_VERSION, result,
                                           validateManifestForSelection, &renderer)) {
    LOG_ERR("SCT", "Failed to read visible-text offset for page %u", page);
    if (readFailure) *readFailure = true;
    return std::nullopt;
  }
  return result;
}

std::optional<uint16_t> Section::getPageForVisibleTextOffset(const uint32_t offset, const bool preferFirstAtOffset,
                                                             bool* readFailure) const {
  if (readFailure) *readFailure = false;
  const auto fail = [&]() -> std::optional<uint16_t> {
    if (readFailure) *readFailure = true;
    return std::nullopt;
  };
  const auto findInEntries = [offset, preferFirstAtOffset](const auto& entries) -> std::optional<uint16_t> {
    if (entries.empty()) return std::nullopt;
    uint16_t result = 0;
    for (size_t i = 0; i < entries.size(); i++) {
      const uint32_t pageStart = entries[i].visibleTextOffset;
      if (preferFirstAtOffset && pageStart == offset) {
        return static_cast<uint16_t>(i);
      }
      if (pageStart > offset) break;
      result = static_cast<uint16_t>(i);
    }
    return result;
  };

  if (build_ && !build_->lut.empty()) {
    // Resolve within the active build's known range. Later offsets may still be
    // covered by an on-disk partial that the resumed build has not reached yet.
    if (offset <= build_->lut.back().visibleTextOffset) {
      return findInEntries(build_->lut);
    }
  }

  if (!hasPublishedCache_ || (build_ && !partial_)) return std::nullopt;
  HalFile f;
  if (!Storage.openFileForRead("SCT", filePath, f)) return fail();
  sectionCache::VisibleTextHeader header;
  if (!sectionCache::readVisibleTextHeader(f, SECTION_FILE_VERSION, SECTION_FILE_PARTIAL_VERSION, header,
                                           validateManifestForSelection, &renderer)) {
    LOG_ERR("SCT", "Failed to read visible-text lookup header");
    return fail();
  }
  if (header.pageCount == 0) return std::nullopt;
  const bool partial = header.partial;
  const uint16_t count = header.pageCount;
  const uint32_t visibleLutOffset = header.tableOffset;

  if (!f.seek(visibleLutOffset)) {
    LOG_ERR("SCT", "Failed to seek visible-text LUT");
    return fail();
  }
  uint16_t result = 0;
  uint32_t lastPageStart = 0;
  constexpr uint32_t BATCH_PAGE_COUNT = 32;
  uint32_t starts[BATCH_PAGE_COUNT];  // 128-byte stack buffer; offsets stay in file order for ties.
  for (uint32_t base = 0; base < count; base += BATCH_PAGE_COUNT) {
    const uint32_t batch = std::min<uint32_t>(BATCH_PAGE_COUNT, count - base);
    const size_t bytes = batch * sizeof(uint32_t);
    if (f.read(starts, bytes) != static_cast<int>(bytes)) {
      LOG_ERR("SCT", "Failed to read visible-text LUT batch");
      return fail();
    }
    for (uint32_t i = 0; i < batch; ++i) {
      lastPageStart = starts[i];
      if (lastPageStart > offset) return result;
      result = static_cast<uint16_t>(base + i);
      if (preferFirstAtOffset && lastPageStart == offset) return result;
    }
  }
  if (partial && offset > lastPageStart) {
    return std::nullopt;
  }
  return result;
}
