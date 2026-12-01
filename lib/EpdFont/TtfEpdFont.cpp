#include "TtfEpdFont.h"

#include "ShapingTokens.h"
#include "TtfCoverage.h"

#if CROSSPOINT_VECTOR_FONTS

#include <IndicScripts.h>
#include <Logging.h>
#include <MemoryManager.h>
#include <OtTable.h>
#include <Utf8.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <mutex>

namespace {

// Cache growth policy: PsramAlloc ABORTS when fiFontMalloc fails, and vector
// doubling transiently needs old+new blocks, so every cache expansion must be
// an exact, heap-checked reserve. On no-PSRAM boards the block lands in
// internal DRAM and must leave working headroom for the rest of the system.
bool canGrow(const size_t bytes) {
  if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= bytes) return true;
  return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= bytes &&
         heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= bytes + 12 * 1024;
}

// Exact reserve to `need` rounded up to `step`, capped at `ceil`. Returns
// false (leaving the vector untouched) when the heap cannot fund it.
template <typename V>
bool reserveChecked(V& v, const size_t need, const size_t step, const size_t ceil) {
  if (v.capacity() >= need) return true;
  size_t newCap = ((need + step - 1) / step) * step;
  if (newCap > ceil) newCap = ceil;
  if (newCap < need) newCap = need;  // need may legitimately exceed ceil rounding
  if (!canGrow(newCap * sizeof(typename V::value_type))) return false;
  v.reserve(newCap);
  return true;
}
}  // namespace

void TtfEpdFont::addResidentSource(const uint8_t style, const uint8_t* data, const uint32_t len) {
  if (style >= 4 || data == nullptr || len == 0) return;
  for (auto& shaper : shapers_) shaper.reset();
  std::fill(std::begin(shapingCoverage_), std::end(shapingCoverage_), 0);
  Source& s = sources_[style];
  s = Source{};
  s.present = true;
  s.streamed = false;
  s.data = data;
  s.len = len;
}

void TtfEpdFont::addStreamSource(const uint8_t style, const freeink::font::FtFont::ReadFn read, void* ctx,
                                 const unsigned long fileSize) {
  if (style >= 4 || read == nullptr || fileSize == 0) return;
  for (auto& shaper : shapers_) shaper.reset();
  std::fill(std::begin(shapingCoverage_), std::end(shapingCoverage_), 0);
  Source& s = sources_[style];
  s = Source{};
  s.present = true;
  s.streamed = true;
  s.read = read;
  s.ctx = ctx;
  s.fileSize = fileSize;
}

unsigned long TtfEpdFont::sourceRead(void* ctx, const unsigned long offset, unsigned char* buffer,
                                     const unsigned long count) {
  auto& source = *static_cast<Source*>(ctx);
  const unsigned long read = source.read(source.ctx, offset, buffer, count);
  if (count && read != count) source.readFailed = true;
  return read;
}

void TtfEpdFont::resolveFaces() {
  // Map each style face onto the best available source. Regular (0) anchors the
  // family; the others prefer an explicit file, then fall back to synthesizing
  // from a related source (wght axis / faux bold for weight, ital axis / oblique
  // for slant — all handled inside FtFont).
  const bool haveB = sources_[Bold].present;
  const bool haveI = sources_[Italic].present;
  const bool haveBI = sources_[BoldItalic].present;

  // regular
  faces_[Regular].srcIndex = Regular;
  faces_[Regular].weight = 400;
  faces_[Regular].wantItalic = false;

  // bold
  faces_[Bold].srcIndex = haveB ? Bold : Regular;
  faces_[Bold].weight = haveB ? 400 : 700;
  faces_[Bold].wantItalic = false;

  // italic
  faces_[Italic].srcIndex = haveI ? Italic : Regular;
  faces_[Italic].weight = 400;
  faces_[Italic].wantItalic = !haveI;  // oblique/axis only when using the roman source

  // bold-italic: dedicated file > bold-of-italic-file > italic-of-bold-file > roman
  Face& bi = faces_[BoldItalic];
  if (haveBI) {
    bi.srcIndex = BoldItalic;
    bi.weight = 400;
    bi.wantItalic = false;
  } else if (haveI) {
    bi.srcIndex = Italic;
    bi.weight = 700;  // wght axis / faux bold on the italic design
    bi.wantItalic = false;
  } else if (haveB) {
    bi.srcIndex = Bold;
    bi.weight = 400;
    bi.wantItalic = true;  // oblique on the bold design
  } else {
    bi.srcIndex = Regular;
    bi.weight = 700;
    bi.wantItalic = true;
  }
}

bool TtfEpdFont::load(const uint16_t pointSize, const bool twoBit, const size_t glyphCacheBytes,
                      const uint16_t maxGlyphs) {
  loaded_ = false;
  for (auto& shaper : shapers_) shaper.reset();
  std::fill(std::begin(shapingCoverage_), std::end(shapingCoverage_), 0);
  pendingFrameRetry_ = false;
  retryDeferred_ = false;
  glyphRetryDelay_ = glyphRetryWait_ = 0;
  master_ = nullptr;
  for (uint8_t& lock : faceLocks_) lock = 0;
  if (!sources_[Regular].present) return false;
  pointSize_ = pointSize;
  // CrossPoint speaks point-size-at-150-DPI (matching the .cpfont converter's
  // FT_Set_Char_Size(size, size, 150, 150)); FreeInkFont speaks pixels. Convert
  // so vector fonts match the on-glyph size and metrics of the bitmap fonts:
  //   ppem = pointSize * 150 / 72, kept in 26.6 so the fractional part survives
  // (glyphs raster and advance at the exact ppem; the per-face sizePx is the
  // rounded form for the integer-pixel Font API).
  size26_6_ = (static_cast<uint32_t>(pointSize) * FONT_RASTER_DPI * 64u + 36u) / 72u;
  const uint16_t sizePx = static_cast<uint16_t>((size26_6_ + 32u) >> 6);
  resolveFaces();
  for (int i = 0; i < 4; ++i) {
    Face& f = faces_[i];
    f.owner = this;
    f.ft = &f.ftStorage_;
    f.twoBit = twoBit;
    f.sizePx = sizePx;
    f.cap = glyphCacheBytes;
    f.maxGlyphs = maxGlyphs;
    f.inited = false;
    f.ready = false;
    f.initFailures = 0;
    f.initRetryDelay = 0;
    f.initRetryWait = 0;
    // Flush the glyph/kern caches, not just the arena cursor: faultGlyph
    // consults the lookup tables before anything else, so entries rasterized
    // at a previous size would serve stale metrics — and their bitmaps get
    // overwritten as new-size glyphs refill the arena from offset 0.
    flushFace(f);
    f.ligPairCount = 0;                  // re-resolved in initFace; stale pairs must not leak
    for (uint32_t& g : f.ligGid) g = 0;  // across a reload with new sources
  }
  initFace(faces_[0]);  // regular eagerly: validates the font + gives metrics
  if (!faces_[0].ready) return false;
  for (int i = 1; i < 4; ++i) setupFace(faces_[i]);  // handlers + placeholder metrics (regular's)
  loaded_ = true;
  return true;
}

bool TtfEpdFont::loadVariantOf(TtfEpdFont& master, const uint16_t pointSize, const bool twoBit,
                               const size_t glyphCacheBytes, const uint16_t maxGlyphs) {
  loaded_ = false;
  for (auto& shaper : shapers_) shaper.reset();
  std::fill(std::begin(shapingCoverage_), std::end(shapingCoverage_), 0);
  pendingFrameRetry_ = false;
  retryDeferred_ = false;
  glyphRetryDelay_ = glyphRetryWait_ = 0;
  TtfEpdFont* root = &master;
  while (root->master_) root = root->master_;
  if (!root->loaded_) return false;
  master_ = root;
  privateShapingFaces_ = root->privateShapingFaces_;
  for (uint8_t& lock : faceLocks_) lock = 0;
  pointSize_ = pointSize;
  size26_6_ = (static_cast<uint32_t>(pointSize) * FONT_RASTER_DPI * 64u + 36u) / 72u;
  const uint16_t sizePx = static_cast<uint16_t>((size26_6_ + 32u) >> 6);
  for (int i = 0; i < 4; ++i) {
    Face& f = faces_[i];
    const Face& mf = root->faces_[i];
    f.owner = this;
    f.ft = mf.ft;
    f.srcIndex = mf.srcIndex;
    f.weight = mf.weight;
    f.wantItalic = mf.wantItalic;
    f.twoBit = twoBit;
    f.sizePx = sizePx;
    f.cap = glyphCacheBytes;
    f.maxGlyphs = maxGlyphs;
    f.inited = false;
    f.ready = false;
    f.initFailures = 0;
    f.initRetryDelay = 0;
    f.initRetryWait = 0;
    flushFace(f);
    f.ligPairCount = 0;
    for (uint32_t& g : f.ligGid) g = 0;
  }
  initFace(faces_[0]);
  if (!faces_[0].ready) return false;
  for (int i = 1; i < 4; ++i) setupFace(faces_[i]);
  loaded_ = true;
  return true;
}

void TtfEpdFont::initFace(Face& f) {
  if (master_) {
    const size_t idx = static_cast<size_t>(&f - faces_);
    Face& mf = master_->faces_[idx];
    if (f.inited && f.ready && mf.ready) return;
    if (f.initFailures >= 2) return;
    if (!mf.ready) master_->initFace(mf);
    f.ready = mf.ready;
    f.inited = mf.inited;
    if (!f.ready) {
      f.initFailures++;
      return;
    }
    f.initFailures = 0;
    f.initRetryDelay = 0;
    f.initRetryWait = 0;
    f.ligPairCount = mf.ligPairCount;
    for (int i = 0; i < 5; ++i) {
      f.ligGid[i] = mf.ligGid[i];
      f.ligPairs[i] = mf.ligPairs[i];
    }
    setupFace(f);
    return;
  }
  if (f.inited && f.ready) return;
  if (f.initFailures >= 2) return;
  Source& s = sources_[f.srcIndex];
  if (!s.present) {
    f.ready = false;
    f.inited = true;
    return;
  }
  const auto tryInit = [&]() {
    s.readFailed = false;
    const bool ok = s.streamed ? f.ft->initStream(sourceRead, &s, s.fileSize, f.sizePx, f.weight, f.wantItalic)
                               : f.ft->init(s.data, s.len, f.sizePx, f.weight, f.wantItalic);
    if (!ok) return false;
    if (s.readFailed) {
      f.ft->deinit();
      return false;
    }
    // Full auto-hinting + stem darkening pair with the BW-aware quantizer in
    // faultGlyph: the 50% ink threshold needs stems snapped to full-coverage
    // pixels or strokes break up / vary per letter on BW page turns (see
    // platformio.ini's FREEINK_FONT_ENABLE_AUTOHINT note). Auto (both axes)
    // rather than Light (vertical only): Light leaves stem WIDTHS fractional,
    // so the ink threshold prints the same-width stem as 1px or 2px depending
    // on each glyph's horizontal phase — visibly uneven letter weights. Auto
    // equalizes stem widths across the face. Darkening nudges borderline-thin
    // strokes over the threshold.
    freeink::font::FtFont::RenderOptions ro;
    ro.hinting = freeink::font::FtFont::HintingMode::Auto;
    ro.stemDarkening = true;
    if (!f.ft->setRenderOptions(ro)) {
      LOG_ERR("TTF", "Auto hinting unavailable (FREEINK_FONT_ENABLE_AUTOHINT not compiled)");
    }
    // GPOS kerning for RESIDENT faces only (they borrow a view into the font
    // bytes — free). Unlike GSUB, GPOS must stay resident for render-time
    // pair queries, and a STREAMED face would need an owned DRAM copy exactly
    // when the C3 is poorest (a font big enough to stream, i.e. CJK, where
    // Latin pair kerning barely matters). Budget 0 = streamed faces skip it.
    f.ft->setGposByteBudget(0);
    s.readFailed = false;
    resolveLigatures(f);
    if (s.readFailed) {
      f.ft->deinit();
      return false;
    }
    return true;
  };
  f.ready = tryInit();
  if (!f.ready) {
    evictionLocked_ = true;
    freeink::MemoryManager::instance().ensureFree(16 * 1024);
    evictionLocked_ = false;
    f.ready = tryInit();
  }
  if (!f.ready) {
    // Bound recovery work when initialization repeatedly fails.
    f.inited = false;
    f.initFailures++;
    return;
  }
  f.inited = true;
  f.initFailures = 0;
  f.initRetryDelay = 0;
  f.initRetryWait = 0;
  // Caches are NOT pre-reserved: the byte arena (f.bmp) and the glyph tables
  // grow on demand in faultGlyph and converge on the book's page needs (see the
  // header's memory note). f.cap is only the hard ceiling that triggers a flush.
  setupFace(f);
}

void TtfEpdFont::resolveLigatures(Face& f) {
  // One GSUB pass per face init: resolve the standard Latin ligatures to glyph
  // IDs, then drop the table — nothing else queries GSUB, so a streamed face
  // never keeps its (budgeted) table copy resident.
  static constexpr uint32_t kComps[5][3] = {
      {'f', 'f', 0}, {'f', 'i', 0}, {'f', 'l', 0}, {'f', 'f', 'i'}, {'f', 'f', 'l'}};
  f.ft->setGsubByteBudget(48 * 1024);  // C3 DRAM discipline: oversized GSUB → no ligatures, not OOM
  for (int i = 0; i < 5; ++i) f.ligGid[i] = f.ft->ligatureGlyphId(kComps[i], kComps[i][2] ? 3 : 2);
  f.ft->releaseLigatureTable();

  // Pair table for EpdFont::applyLigatures(), keyed on the U+FB00–FB04
  // presentation codepoints. A ligature is usable if GSUB named a glyph or the
  // cmap maps the presentation codepoint directly. Entries are appended in
  // ascending key order (the ff/fi/fl keys sort below the FB00-chained ones).
  auto avail = [&f](const int i) { return f.ligGid[i] != 0 || f.ft->hasGlyph(0xFB00u + i); };
  f.ligPairCount = 0;
  auto add = [&f](const uint32_t left, const uint32_t right, const uint32_t out) {
    f.ligPairs[f.ligPairCount++] = EpdLigaturePair{(left << 16) | right, out};
  };
  if (avail(0)) add('f', 'f', 0xFB00);
  if (avail(1)) add('f', 'i', 0xFB01);
  if (avail(2)) add('f', 'l', 0xFB02);
  if (avail(0)) {  // ffi/ffl chain through the ff result as the new left
    if (avail(3)) add(0xFB00, 'i', 0xFB03);
    if (avail(4)) add(0xFB00, 'l', 0xFB04);
  }
}

void TtfEpdFont::setupFace(Face& f) {
  // Metrics from this face once live, else borrow the (always-live) regular
  // face's — same font/size, so a fine placeholder until this face is faulted.
  freeink::font::FtFont& src = f.ready ? *f.ft : *faces_[0].ft;
  // Fractional-ppem line metrics, rounded once here rather than per-call.
  freeink::font::FtFont::LineMetrics lm;
  int ascent, lineHeight;
  if (src.lineMetrics26_6(f.owner->size26_6_, lm)) {
    ascent = static_cast<int>((lm.ascender26_6 + 32) >> 6);
    lineHeight = static_cast<int>((lm.height26_6 + 32) >> 6);
  } else {
    ascent = src.ascent(f.sizePx);
    lineHeight = src.lineHeight(f.sizePx);
  }
  f.data = EpdFontData{};
  f.data.advanceY = static_cast<uint8_t>(lineHeight > 255 ? 255 : (lineHeight < 0 ? 0 : lineHeight));
  f.data.ascender = ascent;
  f.data.descender = lineHeight - ascent > 0 ? lineHeight - ascent : 0;
  f.data.is2Bit = f.twoBit;
  f.data.glyphMissHandler = &TtfEpdFont::missThunk;
  f.data.glyphMissCtx = &f;
  f.data.coverageHandler = &TtfEpdFont::coverageThunk;
  f.data.vectorBitmapHandler = &TtfEpdFont::bitmapThunk;
  // GSUB-derived ligature pairs (resolveLigatures). Empty until this face
  // inits — a lazy style renders its first pass ligature-free, then picks
  // them up once its glyphs fault the face in.
  f.data.ligaturePairs = f.ligPairCount ? f.ligPairs : nullptr;
  f.data.ligaturePairCount = f.ligPairCount;
  f.data.kernHandler = &TtfEpdFont::kernThunk;
  f.data.shapeHandler = &TtfEpdFont::shapeThunk;
}

void TtfEpdFont::flushFace(Face& f) {
  f.glyphs.clear();
  f.cps.clear();
  f.slot.clear();
  f.kernKeys.clear();
  f.kernVals.clear();
  f.used = 0;
  f.retained = false;
  f.incomplete = false;
}

void TtfEpdFont::clearCache() {
  for (Face& f : faces_) {
    if (f.inited) flushFace(f);
  }
}

bool TtfEpdFont::advanceInitRetry(Face& f) {
  if (!f.initFailures) return false;
  if (f.initRetryWait) {
    --f.initRetryWait;
    f.initFailures = 2;
    return false;
  } else {
    f.initFailures = 0;
    f.initRetryDelay = std::min<uint8_t>(f.initRetryDelay ? f.initRetryDelay * 2 : 1, 32);
    f.initRetryWait = f.initRetryDelay;
    return true;
  }
}

bool TtfEpdFont::beginRenderFrame() {
  bool retry = false;
  retryDeferred_ = false;
  if (pendingFrameRetry_) {
    if (glyphRetryWait_) {
      --glyphRetryWait_;
      retryDeferred_ = true;
    } else {
      pendingFrameRetry_ = false;
      retry = true;
      glyphRetryDelay_ = std::min<uint8_t>(glyphRetryDelay_ ? glyphRetryDelay_ * 2 : 1, 32);
      glyphRetryWait_ = glyphRetryDelay_;
    }
  } else {
    glyphRetryDelay_ = glyphRetryWait_ = 0;
  }
  for (Face& f : faces_) {
    if (f.incomplete && !retryDeferred_) {
      flushFace(f);
    }
    f.retained = !f.glyphs.empty();
    retry |= advanceInitRetry(f);
  }
  return retry;
}

void TtfEpdFont::finishRenderScope() {
  for (Face& f : faces_) {
    // Kerning lookup failures cannot be distinguished from a genuine zero.
    f.kernKeys.clear();
    f.kernVals.clear();
    f.retained = !f.glyphs.empty();
  }
}

void TtfEpdFont::releaseResidentCaches() {
  if (evictionLocked_) return;  // mid-fault: this font's faces are live
  for (auto& shaper : shapers_)
    if (shaper) shaper->release();
  for (int i = 0; i < 4; ++i) {
    Face& f = faces_[i];
    f.initFailures = 0;
    f.initRetryDelay = 0;
    f.initRetryWait = 0;
    // Actually RELEASE the caches (swap-with-empty frees capacity; clear() alone
    // would not).
    flushFace(f);
    freeink::font::PsramVector<uint8_t>().swap(f.bmp);
    freeink::font::PsramVector<EpdGlyph>().swap(f.glyphs);
    freeink::font::PsramVector<uint32_t>().swap(f.cps);
    freeink::font::PsramVector<uint16_t>().swap(f.slot);
    freeink::font::PsramVector<uint64_t>().swap(f.kernKeys);
    freeink::font::PsramVector<int8_t>().swap(f.kernVals);
    // Keep the regular face's FreeType face live so coverage()/metrics still
    // answer without a reload (mirrors SD keeping its interval table resident).
    // Shed the lazy bold/italic/bold-italic faces entirely; they re-init on the
    // next glyph fault for that style.
    if (i == 0) continue;
    if (master_) {
      f.inited = false;
      f.ready = false;
      continue;
    }
    if (faceLocks_[i] > 0) continue;
    if (f.inited) {
      f.ft->deinit();
      f.inited = false;
      f.ready = false;
    }
  }
}

const EpdGlyph* TtfEpdFont::faultGlyph(Face& f, const uint32_t cp) {
  if (!f.inited || (master_ && !master_->faces_[&f - faces_].ready)) initFace(f);
  if (!f.ready) return nullptr;
  {
    const auto it = std::lower_bound(f.cps.begin(), f.cps.end(), cp);
    if (it != f.cps.end() && *it == cp) return &f.glyphs[f.slot[static_cast<size_t>(it - f.cps.begin())]];
  }

  // Resolve to a glyph ID: cmap first, then the GSUB result for the ligature
  // presentation codepoints (whose glyphs commonly have no cmap entry at all).
  TtfEpdFont* const sourceOwner = master_ ? master_ : this;
  Source& source = sourceOwner->sources_[f.srcIndex];
  source.readFailed = false;
  freeink::font::FtFont::GlyphId gid = shaping::isGlyphKey(cp) ? shaping::glyphIdForKey(cp) : f.ft->glyphId(cp);
  if (source.readFailed) {
    f.incomplete = true;
    pendingFrameRetry_ = true;
    return nullptr;
  }
  if (gid == 0 && cp >= 0xFB00u && cp <= 0xFB04u) gid = f.ligGid[cp - 0xFB00u];
  if (gid == 0 && cp != REPLACEMENT_GLYPH) return nullptr;

  const size_t faceIdx = static_cast<size_t>(&f - faces_);
  FaceLock lock(master_ ? master_ : this, faceIdx);

  // The metrics pass costs a second glyph load per miss, but retains the
  // fractional advance; GlyphBitmap.advance is whole pixels. Truncate to 12.4
  // below so only the renderer rounds advance + kerning to whole pixels.
  const uint32_t size26_6 = f.owner->size26_6_;
  freeink::font::FtFont::GlyphMetrics gm;
  const bool haveMetrics = f.ft->metricsGlyph26_6(gid, size26_6, gm);
  const freeink::font::GlyphBitmap* g = f.ft->rasterizeGlyph26_6(gid, size26_6);
  bool incomplete = !haveMetrics || !g || source.readFailed || (g->width && g->height && !g->pixels);
  uint32_t px = (g && g->pixels) ? static_cast<uint32_t>(g->width) * g->height : 0;
  size_t bytes = px ? (f.twoBit ? (px + 3) / 4 : (px + 7) / 8) : 0;
  if (bytes > f.cap) {
    incomplete = true;
    bytes = 0;
    px = 0;
  }
  const size_t count = f.glyphs.size() + 1;
  if (f.glyphs.size() >= f.maxGlyphs || f.used + bytes > f.cap ||
      (f.retained && (f.used + bytes > f.bmp.capacity() || count > f.glyphs.capacity() || count > f.cps.capacity() ||
                      count > f.slot.capacity()))) {
    flushFace(f);
  }

  // All growth below is exact and heap-checked (see reserveChecked). On a
  // failed grow, ask the memory manager to evict rebuildable caches (render
  // glyph cache, other fonts' arenas — evictionLocked_ keeps THIS font's
  // faces alive) and retry once. After that: a failed table grow is an
  // uncached miss (caller skips the glyph this pass); a failed arena grow
  // degrades to an advance-only glyph so layout survives.
  static constexpr size_t kTableStep = 64;
  const auto growTables = [&]() {
    return reserveChecked(f.glyphs, f.glyphs.size() + 1, kTableStep, f.maxGlyphs) &&
           reserveChecked(f.cps, f.cps.size() + 1, kTableStep, f.maxGlyphs) &&
           reserveChecked(f.slot, f.slot.size() + 1, kTableStep, f.maxGlyphs);
  };
  const auto evictOthers = [&]() {
    evictionLocked_ = true;
    freeink::MemoryManager::instance().ensureFree(16 * 1024);
    evictionLocked_ = false;
  };
  if (!growTables()) {
    evictOthers();
    if (!growTables()) {
      f.incomplete = true;
      pendingFrameRetry_ = true;
      return nullptr;
    }
  }
  if (px && !reserveChecked(f.bmp, f.used + bytes, 4096, f.cap)) {
    evictOthers();
    if (!reserveChecked(f.bmp, f.used + bytes, 4096, f.cap)) {
      incomplete = true;
      bytes = 0;
      px = 0;
    }
  }

  EpdGlyph eg{};
  const int32_t adv12_4 = haveMetrics ? fp4::truncate26_6_to_4(gm.advance26_6) : (g ? g->advance << 4 : 0);
  eg.advanceX = static_cast<uint16_t>(adv12_4 < 0 ? 0 : adv12_4);
  if (px && g && g->pixels) {
    // Grow the byte arena on demand toward the book's page high-water mark.
    // flush above guarantees f.used + bytes <= f.cap, so this never exceeds the
    // ceiling; capacity is retained across page turns (clearCache keeps it).
    if (f.bmp.size() < f.used + bytes) f.bmp.resize(f.used + bytes, 0);
    uint8_t* dst = f.bmp.data() + f.used;
    if (f.twoBit) {
      // Keep the .cpfont 25/50/75% coverage thresholds and stroke weight.
      ttfCoverage::packTwoBit(g->pixels, px, dst);
    } else {
      for (size_t i = 0; i < bytes; ++i) dst[i] = 0;
      for (uint32_t i = 0; i < px; ++i) {
        if (g->pixels[i] >= 128) dst[i >> 3] |= static_cast<uint8_t>(1u << (7 - (i & 7)));
      }
    }
    eg.width = static_cast<uint8_t>(g->width);
    eg.height = static_cast<uint8_t>(g->height);
    eg.left = g->xoff;
    // FreeInkFont's yoff is negative-above (top offset from baseline); CrossPoint's
    // EpdGlyph.top is positive-above (renderer computes screen Y = cursorY - top,
    // matching the .cpfont converter's top = FreeType bitmap_top). Flip the sign.
    eg.top = static_cast<int16_t>(-g->yoff);
    eg.dataOffset = static_cast<uint32_t>(f.used);
    eg.dataLength = static_cast<uint16_t>(bytes);
    f.used += bytes;
  } else {
    eg.dataOffset = static_cast<uint32_t>(f.used);
    eg.dataLength = 0;
  }

  f.glyphs.push_back(eg);
  const uint16_t newIdx = static_cast<uint16_t>(f.glyphs.size() - 1);
  const auto it = std::lower_bound(f.cps.begin(), f.cps.end(), cp);
  const size_t pos = static_cast<size_t>(it - f.cps.begin());
  f.cps.insert(it, cp);
  f.slot.insert(f.slot.begin() + pos, newIdx);
  f.incomplete |= incomplete;
  pendingFrameRetry_ |= incomplete;
  return &f.glyphs[newIdx];
}

int8_t TtfEpdFont::faultKern(Face& f, const uint32_t leftCp, const uint32_t rightCp) {
  if (leftCp == 0 || rightCp == 0) return 0;
  if (!f.inited || (master_ && !master_->faces_[&f - faces_].ready)) initFace(f);
  if (!f.ready) return 0;
  const uint64_t key = (uint64_t(leftCp) << 32) | rightCp;
  {
    const auto it = std::lower_bound(f.kernKeys.begin(), f.kernKeys.end(), key);
    if (it != f.kernKeys.end() && *it == key) return f.kernVals[static_cast<size_t>(it - f.kernKeys.begin())];
  }

  // 26.6 → 4.4 (round-half-away), clamped to the int8 contract (±8px, far
  // beyond any real kern at reader sizes).
  TtfEpdFont* const sourceOwner = master_ ? master_ : this;
  Source& source = sourceOwner->sources_[f.srcIndex];
  source.readFailed = false;
  const int32_t k26 = f.ft->kerning26_6(leftCp, rightCp, f.owner->size26_6_);
  if (source.readFailed) {
    f.incomplete = true;
    pendingFrameRetry_ = true;
  }
  int32_t k4 = (k26 + (k26 < 0 ? -2 : 2)) / 4;
  if (k4 < -128) k4 = -128;
  if (k4 > 127) k4 = 127;

  // Text uses few distinct pairs; the cap only guards against pathological
  // content churning the cache without bound.
  static constexpr size_t kKernCap = 512;
  if (f.kernKeys.size() >= kKernCap) {
    f.kernKeys.clear();
    f.kernVals.clear();
  }
  // One-time exact reserve: with capacity pinned at the cap, the sorted
  // inserts below never touch the allocator. Uncached result if the heap
  // cannot fund the cache at all.
  if (!reserveChecked(f.kernKeys, kKernCap, kKernCap, kKernCap) ||
      !reserveChecked(f.kernVals, kKernCap, kKernCap, kKernCap)) {
    return static_cast<int8_t>(k4);
  }
  const auto it = std::lower_bound(f.kernKeys.begin(), f.kernKeys.end(), key);
  const size_t pos = static_cast<size_t>(it - f.kernKeys.begin());
  f.kernKeys.insert(it, key);
  f.kernVals.insert(f.kernVals.begin() + pos, static_cast<int8_t>(k4));
  return static_cast<int8_t>(k4);
}

const EpdGlyph* TtfEpdFont::missThunk(void* ctx, const uint32_t codepoint) {
  Face* f = static_cast<Face*>(ctx);
  return f->owner->faultGlyph(*f, codepoint);
}
int8_t TtfEpdFont::kernThunk(void* ctx, const uint32_t leftCp, const uint32_t rightCp) {
  Face* f = static_cast<Face*>(ctx);
  return f->owner->faultKern(*f, leftCp, rightCp);
}
bool TtfEpdFont::shapeThunk(void* ctx, const char* utf8, TextBuffer* out) {
  Face* face = static_cast<Face*>(ctx);
  TtfEpdFont* owner = face->owner;
  TtfEpdFont* sourceOwner = owner->master_ ? owner->master_ : owner;
  Source& source = sourceOwner->sources_[face->srcIndex];
  const size_t faceIndex = static_cast<size_t>(face - owner->faces_);
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  if (owner->shapingCoverage_[face->srcIndex] == 0) {
    Face* probe = face->srcIndex == owner->faces_[0].srcIndex ? &owner->faces_[0] : face;
    if (!probe->inited || (owner->master_ && !owner->master_->faces_[probe - owner->faces_].ready))
      owner->initFace(*probe);
    if (!probe->ready) {
      ComplexShaper::noteLayoutFailure();
      return false;
    }
    source.readFailed = false;
    const bool drawsIndic =
        std::any_of(std::begin(indic::SCRIPTS), std::end(indic::SCRIPTS),
                    [probe](const indic::ScriptInfo& script) { return probe->ft->hasGlyph(script.probe); });
    if (source.readFailed) {
      ComplexShaper::noteLayoutFailure();
      owner->pendingFrameRetry_ = true;
      return false;
    }
    owner->shapingCoverage_[face->srcIndex] = drawsIndic ? 1 : 2;
  }
  if (owner->shapingCoverage_[face->srcIndex] != 1) return false;
  if (!face->inited || (owner->master_ && !owner->master_->faces_[faceIndex].ready)) owner->initFace(*face);
  if (!face->ready) {
    ComplexShaper::noteLayoutFailure();
    return false;
  }
  auto& shaper = owner->shapers_[faceIndex];
  if (!shaper) {
    shaper.reset(new (std::nothrow) ComplexShaper());
    if (!shaper) {
      ComplexShaper::noteLayoutFailure();
      return false;
    }
    shaper->setTableSource(&TtfEpdFont::loadShapeTable, &source, owner->privateShapingFaces_);
    shaper->setAdvanceSource(face->weight != 400 ? &TtfEpdFont::shapeAdvance : nullptr, face);
    shaper->setScale(owner->size26_6_);
  }
  return shaper->shape(utf8, *out);
}

int32_t TtfEpdFont::shapeAdvance(void* ctx, uint32_t glyph) {
  Face* face = static_cast<Face*>(ctx);
  freeink::font::FtFont::GlyphMetrics metrics;
  TtfEpdFont* owner = face->owner;
  TtfEpdFont* sourceOwner = owner->master_ ? owner->master_ : owner;
  Source& source = sourceOwner->sources_[face->srcIndex];
  source.readFailed = false;
  FaceLock lock(owner, static_cast<size_t>(face - owner->faces_));
  const bool valid = face->ready && face->ft->metricsGlyph26_6(glyph, owner->size26_6_, metrics);
  if (!valid || source.readFailed) {
    ComplexShaper::noteSourceUnavailable();
    owner->pendingFrameRetry_ = true;
    return -1;
  }
  return metrics.advance26_6;
}

bool TtfEpdFont::readShapeSource(const Source& source, uint32_t offset, uint8_t* buffer, uint32_t count) {
  if (!source.present) return false;
  if (!source.streamed) {
    if (offset > source.len || count > source.len - offset) return false;
    memcpy(buffer, source.data + offset, count);
    return true;
  }
  if (offset > source.fileSize || count > source.fileSize - offset) return false;
  if (source.read(source.ctx, offset, buffer, count) == count) return true;
  ComplexShaper::noteSourceUnavailable();
  return false;
}

bool TtfEpdFont::readSfntHeader(const Source& source, uint32_t* base, uint8_t (&header)[12]) {
  *base = 0;
  if (!readShapeSource(source, 0, header, sizeof(header))) return false;
  if (ot::Table(header, sizeof(header)).u32(0) != ot::tag("ttcf")) return true;
  uint8_t first[4];
  if (!readShapeSource(source, 12, first, sizeof(first))) return false;
  *base = ot::Table(first, sizeof(first)).u32(0);
  return readShapeSource(source, *base, header, sizeof(header));
}

uint8_t* TtfEpdFont::loadShapeTable(void* ctx, uint32_t tag, uint32_t* length) {
  const auto& source = *static_cast<const Source*>(ctx);
  uint32_t base;
  uint8_t header[12];
  if (!readSfntHeader(source, &base, header)) return nullptr;
  const uint16_t tables = ot::Table(header, sizeof(header)).u16(4);
  if (tables > 256 || static_cast<uint64_t>(base) + 12 + 16ull * tables > UINT32_MAX) return nullptr;
  for (uint16_t i = 0; i < tables; ++i) {
    uint8_t record[16];
    if (!readShapeSource(source, base + 12 + 16u * i, record, sizeof(record))) return nullptr;
    const ot::Table entry(record, sizeof(record));
    if (entry.u32(0) != tag) continue;
    const uint32_t offset = entry.u32(8), size = entry.u32(12);
    auto* table = static_cast<uint8_t*>(ComplexShaper::allocate(size ? size : 1));
    if (!table) return nullptr;
    if (!readShapeSource(source, offset, table, size)) {
      ComplexShaper::deallocate(table);
      return nullptr;
    }
    *length = size;
    return table;
  }
  return nullptr;
}

const uint8_t* TtfEpdFont::bitmapThunk(void* ctx, const EpdGlyph* glyph) {
  if (glyph == nullptr || glyph->dataLength == 0) return nullptr;
  return static_cast<Face*>(ctx)->bmp.data() + glyph->dataOffset;
}
bool TtfEpdFont::coverageThunk(void* ctx, const uint32_t codepoint) {
  if (shaping::isGlyphKey(codepoint)) return true;
  // All styles share one file → coverage comes from the always-live regular face.
  Face& reg = static_cast<Face*>(ctx)->owner->faces_[0];
  TtfEpdFont* const owner = reg.owner;
  TtfEpdFont* const sourceOwner = owner->master_ ? owner->master_ : owner;
  Source& source = sourceOwner->sources_[reg.srcIndex];
  source.readFailed = false;
  const bool covered = reg.ft->hasGlyph(codepoint);
  if (source.readFailed) {
    reg.incomplete = true;
    owner->pendingFrameRetry_ = true;
    return false;
  }
  if (covered) return true;
  // Ligature presentation codepoints resolvable through GSUB despite no cmap
  // entry (some EPUBs carry literal U+FB01/U+FB02 in their text).
  return codepoint >= 0xFB00u && codepoint <= 0xFB04u && reg.ligGid[codepoint - 0xFB00u] != 0;
}

EpdFontFamily TtfEpdFont::family() const {
  return EpdFontFamily(pointSize_, &faces_[0].font, &faces_[1].font, &faces_[2].font, &faces_[3].font);
}

void TtfEpdFont::usePrivateShapingFaces() {
  privateShapingFaces_ = true;
  for (auto& shaper : shapers_) shaper.reset();
}

bool TtfEpdFont::shapedFaceIdentity(uint8_t style, shapedFontIdentity::Digest& out) const {
  if (!loaded_ || style >= 4) return false;
  const TtfEpdFont* sourceOwner = master_ ? master_ : this;
  const Source& source = sourceOwner->sources_[faces_[style].srcIndex];
  const uint64_t length = source.present ? (source.streamed ? source.fileSize : source.len) : 0;
  if (length > UINT32_MAX) return false;
  const auto read = [](void* ctx, uint64_t offset, uint8_t* bytes, size_t count) {
    if (offset > UINT32_MAX || count > UINT32_MAX) return false;
    return readShapeSource(*static_cast<const Source*>(ctx), static_cast<uint32_t>(offset), bytes,
                           static_cast<uint32_t>(count));
  };
  return shapedFontIdentity::calculate(read, const_cast<Source*>(&source), length, out);
}

bool TtfEpdFont::prepareShapedReplacement(uint8_t style, std::unique_ptr<TtfEpdFont>& replacement,
                                          shapedFontIdentity::Digest& regularDigest,
                                          shapedFontIdentity::Digest& styleDigest) const {
  if (!loaded_ || master_ || style >= 4) return false;
  shapedFontIdentity::Digest regularBefore{}, styleBefore{}, regularAfter{}, styleAfter{};
  const bool sameSource = faces_[Regular].srcIndex == faces_[style].srcIndex;
  if (!shapedFaceIdentity(Regular, regularBefore)) return false;
  if (sameSource)
    styleBefore = regularBefore;
  else if (!shapedFaceIdentity(style, styleBefore))
    return false;
  auto fresh = std::unique_ptr<TtfEpdFont>(new (std::nothrow) TtfEpdFont());
  if (!fresh) return false;
  for (uint8_t i = 0; i < 4; ++i) {
    const Source& source = sources_[i];
    if (!source.present) continue;
    if (source.streamed)
      fresh->addStreamSource(i, source.read, source.ctx, source.fileSize);
    else
      fresh->addResidentSource(i, source.data, source.len);
  }
  const Face& regular = faces_[Regular];
  if (!fresh->load(pointSize_, regular.twoBit, regular.cap, regular.maxGlyphs)) return false;
  if (style != Regular) fresh->initFace(fresh->faces_[style]);
  if (!fresh->faces_[style].ready || !fresh->shapedFaceIdentity(Regular, regularAfter)) return false;
  if (sameSource)
    styleAfter = regularAfter;
  else if (!fresh->shapedFaceIdentity(style, styleAfter))
    return false;
  if (regularBefore != regularAfter || styleBefore != styleAfter) return false;
  fresh->usePrivateShapingFaces();
  replacement = std::move(fresh);
  regularDigest = regularBefore;
  styleDigest = styleBefore;
  return true;
}

bool TtfEpdFont::prepareShapedFamily(uint8_t style, TtfEpdFont* const* variants, size_t count,
                                     std::unique_ptr<TtfEpdFont>& replacement,
                                     std::unique_ptr<TtfEpdFont>* replacements,
                                     shapedFontIdentity::Digest& regularDigest,
                                     shapedFontIdentity::Digest& styleDigest) const {
  if (replacement || count > MAX_SHAPED_VARIANTS || (count && (!variants || !replacements))) return false;
  for (size_t i = 0; i < count; ++i) {
    if (!variants[i] || variants[i]->master_ != this || replacements[i]) return false;
    for (size_t j = 0; j < i; ++j)
      if (variants[i] == variants[j]) return false;
  }
  std::unique_ptr<TtfEpdFont> master;
  std::unique_ptr<TtfEpdFont> staged[MAX_SHAPED_VARIANTS];
  shapedFontIdentity::Digest regular{}, selected{}, regularAfter{}, selectedAfter{};
  if (!prepareShapedReplacement(style, master, regular, selected)) return false;
  for (size_t i = 0; i < count; ++i) {
    staged[i].reset(new (std::nothrow) TtfEpdFont());
    const Face& oldRegular = variants[i]->faces_[Regular];
    if (!staged[i] || !staged[i]->loadVariantOf(*master, variants[i]->pointSize_, oldRegular.twoBit, oldRegular.cap,
                                                oldRegular.maxGlyphs))
      return false;
    staged[i]->usePrivateShapingFaces();
  }
  if (!master->shapedFaceIdentity(Regular, regularAfter)) return false;
  if (master->faces_[Regular].srcIndex == master->faces_[style].srcIndex)
    selectedAfter = regularAfter;
  else if (!master->shapedFaceIdentity(style, selectedAfter))
    return false;
  if (regular != regularAfter || selected != selectedAfter) return false;
  for (size_t i = 0; i < count; ++i) replacements[i] = std::move(staged[i]);
  replacement = std::move(master);
  regularDigest = regular;
  styleDigest = selected;
  return true;
}

bool TtfEpdFont::build(const char* utf8, const uint8_t style, const bool glyphTokens) {
  if (!loaded_ || style >= 4) return false;
  flushFace(faces_[style]);
  return addCoverage(utf8, style, nullptr, nullptr, glyphTokens);
}
bool TtfEpdFont::addCoverage(const char* utf8, const uint8_t style, bool (*shouldYield)(const void*),
                             const void* context, const bool glyphTokens) {
  if (!loaded_ || utf8 == nullptr || style >= 4) return false;
  Face& f = faces_[style];
  if (f.incomplete && !retryDeferred_) flushFace(f);
  // A transient kerning read failure is indistinguishable from a zero pair.
  f.kernKeys.clear();
  f.kernVals.clear();
  const auto* p = reinterpret_cast<const unsigned char*>(utf8);
  while (*p != '\0') {
    if (shouldYield && shouldYield(context)) return false;
    uint32_t cp = utf8NextCodepoint(&p);
    if (glyphTokens && shaping::isGlyphToken(cp)) cp = shaping::glyphKey(cp);
    faultGlyph(f, cp);
  }
  return true;
}

#endif  // CROSSPOINT_VECTOR_FONTS
