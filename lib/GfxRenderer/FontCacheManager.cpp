#include "FontCacheManager.h"

#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include <HalPerformanceTrace.h>
#endif

#include <FontDecompressor.h>
#include <Logging.h>
#include <SdCardFont.h>
#include <ShapingTokens.h>
#include <TtfEpdFont.h>
#include <Utf8.h>

#include <algorithm>
#include <cstring>

FontCacheManager::FontCacheManager(const std::map<int, EpdFontFamily>& fontMap,
                                   const std::map<int, SdCardFont*>& sdCardFonts,
                                   const std::map<int, TtfEpdFont*>& ttfFonts)
    : fontMap_(fontMap), sdCardFonts_(sdCardFonts), ttfFonts_(ttfFonts) {}

void FontCacheManager::setFontDecompressor(FontDecompressor* d) { fontDecompressor_ = d; }

void FontCacheManager::clearCache() { clearCache(false); }

void FontCacheManager::beginRenderFrame() {
#if CROSSPOINT_VECTOR_FONTS
  bool retry = false;
  for (auto& [id, font] : ttfFonts_) {
    if (font) retry |= font->beginRenderFrame();
  }
  if (retry) ++fontRetryGeneration_;
#endif
}

void FontCacheManager::clearCache(const bool retainTtf) {
  if (fontDecompressor_) fontDecompressor_->clearCache();
  for (auto& [id, font] : sdCardFonts_) {
    font->clearCache();
  }
#if CROSSPOINT_VECTOR_FONTS
  for (auto& [id, font] : ttfFonts_) {
    if (font) {
      if (retainTtf)
        font->finishRenderScope();
      else
        font->clearCache();
    }
  }
#else
  (void)retainTtf;
#endif
}

void FontCacheManager::releaseSdFontCaches() {
  if (releaseCb_) releaseCb_(releaseCtx_);
  if (fontDecompressor_) fontDecompressor_->clearCache();
  for (auto& [id, font] : sdCardFonts_) {
    font->releaseResidentCaches();
  }
#if CROSSPOINT_VECTOR_FONTS
  for (auto& [id, font] : ttfFonts_) {
    if (font) font->releaseResidentCaches();
  }
#endif
}

bool FontCacheManager::prewarmCache(int fontId, const char* utf8Text, uint8_t styleMask, bool accumulate,
                                    YieldCheck shouldYield, const void* context, bool glyphTokens) {
  if (shouldYield && shouldYield(context)) return false;
#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
  HalPerformanceTrace::StageScope performanceStage(HalPerformanceTrace::Io::FontPrewarm);
#endif
  // TTF (vector) font prewarm path. This is the single dispatch every draw path
  // funnels through (reader endScanAndPrewarm, the settings preview, UI text),
  // so building here covers them all. TTF keeps reusable glyphs between scopes.
#if CROSSPOINT_VECTOR_FONTS
  auto tit = ttfFonts_.find(fontId);
  if (tit != ttfFonts_.end() && tit->second) {
    for (uint8_t i = 0; i < 4; ++i) {
      if (styleMask & (1 << i)) {
        const bool complete = tit->second->addCoverage(utf8Text, i, shouldYield, context, glyphTokens);
        if (!complete && shouldYield) return false;
      }
    }
    return true;
  }
#endif

  // SD card font prewarm path: prewarm all requested styles in one call
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    int missed = it->second->prewarm(utf8Text, styleMask, /*metadataOnly=*/false, /*loadKernLig=*/true, accumulate,
                                     glyphTokens ? shaping::TextMode::GlyphTokens : shaping::TextMode::Literal);
    if (missed > 0) {
      LOG_DBG("FCM", "prewarmCache(SD): %d glyph(s) not found (styleMask=0x%02X)", missed, styleMask);
    }
    return true;
  }

  // Standard compressed font prewarm path: loop over all requested styles
  if (!fontDecompressor_ || fontMap_.count(fontId) == 0) return true;

  for (uint8_t i = 0; i < 4; i++) {
    if (!(styleMask & (1 << i))) continue;
    if (shouldYield && shouldYield(context)) return false;
    auto style = static_cast<EpdFontFamily::Style>(i);
    const EpdFontData* data = fontMap_.at(fontId).getData(style);
    if (!data || !data->groups) continue;
    int missed = fontDecompressor_->prewarmCache(data, utf8Text);
    if (missed > 0) {
      LOG_DBG("FCM", "prewarmCache: %d glyph(s) not cached for style %d", missed, i);
    }
  }
  return true;
}

void FontCacheManager::logStats(const char* label) {
  if (fontDecompressor_) fontDecompressor_->logStats(label);
  for (auto& [id, font] : sdCardFonts_) {
    font->logStats(label);
  }
}

void FontCacheManager::resetStats() {
  if (fontDecompressor_) fontDecompressor_->resetStats();
  for (auto& [id, font] : sdCardFonts_) {
    font->resetStats();
  }
}

bool FontCacheManager::isScanning() const { return scanMode_ == ScanMode::Scanning; }

uint8_t FontCacheManager::resolveScanStyle(int fontId, EpdFontFamily::Style style) const {
  const uint8_t baseStyle = static_cast<uint8_t>(style) & 0x03;

  const auto sdFont = sdCardFonts_.find(fontId);
  if (sdFont != sdCardFonts_.end()) return sdFont->second->resolveStyle(baseStyle);

  const auto font = fontMap_.find(fontId);
  if (font == fontMap_.end()) return baseStyle;

  const EpdFontData* resolvedData = font->second.getData(static_cast<EpdFontFamily::Style>(baseStyle));
  for (uint8_t candidate = 0; candidate < 4; candidate++) {
    if (font->second.getData(static_cast<EpdFontFamily::Style>(candidate)) == resolvedData) return candidate;
  }
  return baseStyle;
}

void FontCacheManager::recordText(const char* text, int fontId, EpdFontFamily::Style style, bool shapedText) {
  if (!text || *text == '\0') return;

  uint8_t fontSlot = scanFontCount_;
  for (uint8_t i = 0; i < scanFontCount_; i++) {
    if (scanFontIds_[i] == fontId) {
      fontSlot = i;
      break;
    }
  }
  if (fontSlot == scanFontCount_) {
    if (scanFontCount_ >= MAX_SCAN_FONTS) return;
    scanFontIds_[scanFontCount_++] = fontId;
  }

  const uint8_t resolvedStyle = resolveScanStyle(fontId, style);
  const uint8_t group = fontSlot * 4 + resolvedStyle;
  const unsigned char* cursor = reinterpret_cast<const unsigned char*>(text);
  shaping::PendingGlyph pending;
  while (*cursor) {
    uint32_t codepoint = utf8NextCodepoint(&cursor);
    if (codepoint == 0) break;
    if (shapedText && pending.consume(codepoint)) continue;
    if (shapedText && pending.isGlyph(codepoint)) codepoint = shaping::glyphKey(codepoint);
    pending.reset();
    // Small caps draw lowercase letters with their uppercase glyphs.
    if (style & EpdFontFamily::SMALL_CAPS) codepoint = utf8SmallCapsUpper(codepoint);

    const uint32_t packed = (static_cast<uint32_t>(fontSlot) << SCAN_FONT_SHIFT) |
                            (static_cast<uint32_t>(resolvedStyle) << SCAN_STYLE_SHIFT) | codepoint;
    uint32_t* const end = scanCodepoints_ + scanCodepointCount_;
    uint32_t* const pos = std::lower_bound(scanCodepoints_, end, packed);
    if (pos != end && *pos == packed) continue;

    if (scanCodepointCount_ >= MAX_SCAN_CODEPOINTS) {
      if (!scanOverflowWarned_) {
        LOG_DBG("FCM", "Scan codepoint cap (%u) reached; excess glyphs will load on demand",
                static_cast<unsigned>(MAX_SCAN_CODEPOINTS));
        scanOverflowWarned_ = true;
      }
      continue;
    }

    std::memmove(pos + 1, pos, static_cast<size_t>(end - pos) * sizeof(*pos));
    *pos = packed;
    ++scanCodepointCount_;
    scanGroupCounts_[group]++;
  }
}

// --- PrewarmScope implementation ---

FontCacheManager::PrewarmScope::PrewarmScope(FontCacheManager& manager) : manager_(&manager) {
  manager_->scanMode_ = ScanMode::Scanning;
  manager_->clearCache(true);
  manager_->resetStats();
  manager_->scanCodepointCount_ = 0;
  manager_->scanFontCount_ = 0;
  manager_->scanOverflowWarned_ = false;
  memset(manager_->scanGroupCounts_, 0, sizeof(manager_->scanGroupCounts_));
}

bool FontCacheManager::PrewarmScope::endScanAndPrewarm(YieldCheck shouldYield, const void* context) {
  manager_->scanMode_ = ScanMode::None;
  if (manager_->scanCodepointCount_ == 0) return true;

  bool complete = true;

  uint16_t groupStarts[SCAN_GROUP_COUNT] = {};
  for (uint8_t group = 1; group < SCAN_GROUP_COUNT; group++) {
    groupStarts[group] = groupStarts[group - 1] + manager_->scanGroupCounts_[group - 1];
  }

  // Each packed entry provides four bytes, enough for one UTF-8 codepoint.
  // Encoding high groups first means a terminator can overwrite only a group
  // that has already been prewarmed; unread lower groups remain intact.
  for (int group = SCAN_GROUP_COUNT - 1; group >= 0; group--) {
    const uint16_t groupCount = manager_->scanGroupCounts_[group];
    if (groupCount == 0) continue;
    if (shouldYield && shouldYield(context)) {
      complete = false;
      break;
    }

    const uint16_t groupStart = groupStarts[group];
    const uint16_t groupEnd = groupStart + groupCount;
    uint16_t glyphStart = groupStart;
    while (glyphStart < groupEnd && !shaping::isGlyphKey(manager_->scanCodepoints_[glyphStart] & SCAN_CODEPOINT_MASK))
      ++glyphStart;
    const uint8_t fontSlot = static_cast<uint8_t>(group) / 4;
    const uint8_t style = static_cast<uint8_t>(group) & 0x03;
    bool first = true;
    // Encode the higher shaped-key entries first so the terminator cannot
    // overwrite a lower slice that has not been prewarmed yet.
    for (int slice = 0; slice < 2; ++slice) {
      const uint16_t from = slice == 0 ? glyphStart : groupStart;
      const uint16_t to = slice == 0 ? groupEnd : glyphStart;
      if (from == to) continue;
      char* const utf8Text = reinterpret_cast<char*>(manager_->scanCodepoints_ + from);
      char* output = utf8Text;
      for (uint16_t i = from; i < to; ++i) {
        uint32_t cp = manager_->scanCodepoints_[i] & SCAN_CODEPOINT_MASK;
        if (slice == 0) cp = shaping::tokenForGlyphKey(cp);
        output = utf8AppendCodepoint(output, cp);
      }
      *output = '\0';
      complete = manager_->prewarmCache(manager_->scanFontIds_[fontSlot], utf8Text, 1 << style,
                                        /*accumulate=*/!first, shouldYield, context, slice == 0);
      if (!complete) break;
      first = false;
    }
    if (!complete) break;
  }

  manager_->scanCodepointCount_ = 0;
  manager_->scanFontCount_ = 0;
  memset(manager_->scanGroupCounts_, 0, sizeof(manager_->scanGroupCounts_));
  return complete;
}

FontCacheManager::PrewarmScope::~PrewarmScope() {
  if (active_) {
    endScanAndPrewarm();  // no-op if already called
    manager_->clearCache(true);
  }
}

FontCacheManager::PrewarmScope::PrewarmScope(PrewarmScope&& other) noexcept
    : manager_(other.manager_), active_(other.active_) {
  other.active_ = false;
}

FontCacheManager::PrewarmScope FontCacheManager::createPrewarmScope() { return PrewarmScope(*this); }
