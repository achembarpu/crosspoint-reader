#pragma once

// CrossPoint <- FreeInkFont adapter (FreeType, 4-style, lazy, streaming).
//
// Renders one or more TrueType/OpenType files — including OpenType VARIABLE
// fonts — as a CrossPoint EpdFontFamily with regular / bold / italic /
// bold-italic via the FreeInkFont FreeType backend.
//
// STYLE SOURCES. A family can be built from up to four source files, one per
// style role (0=regular, 1=bold, 2=italic, 3=bold-italic); only regular is
// required. Each face resolves to the best available source:
//   * an explicit file for that style, if supplied (e.g. a separate
//     Family-Italic.ttf → true italic letterforms, or a static Family-Bold.ttf);
//   * else the regular source with the wght axis pushed to bold (variable
//     fonts) or a per-glyph outline embolden (static) for bold;
//   * else the regular source with an ital/slnt axis or an oblique shear for
//     italic. Bold-italic combines the two, preferring an italic source's bold.
// So a single variable file yields all four styles, and dropping in dedicated
// Bold/Italic files upgrades those styles to the real designs.
//
// Memory-lean:
//   * STREAMING (addStreamSource) — FreeType pulls bytes from SD on demand, so a
//     multi-MB variable/CJK file never sits in RAM. Use addResidentSource() only
//     for small fonts already held in RAM.
//   * LAZY per-style faces — only the regular face is built up front; bold /
//     italic / bold-italic (and their glyph caches) are created on first use, so
//     a book with no bold pays nothing for it.
//   * per-face glyph caches that GROW TO CONVERGE (no worst-case pre-reserve):
//     the byte arena and glyph tables start empty and grow only to the book's
//     actual page needs, then stop touching the allocator (clearCache keeps the
//     capacity across page turns). Bounded by a hard byte cap that flushes when
//     full, and shed entirely by releaseResidentCaches() on heap-critical
//     transitions — on par with the SD (.cpfont) font system's discipline.
//   * caches live in PSRAM when the board has it (FontPsram / FontAlloc), so
//     glyph arenas don't consume scarce internal SRAM.
//
// Lifetime: every configured source (resident bytes or streamed read source,
// e.g. an open SD file) is BORROWED and must outlive this object, which must
// outlive any GfxRenderer registration.

#include "VectorFontSupport.h"

#if CROSSPOINT_VECTOR_FONTS

#include <FontPsram.h>
#include <FtFont.h>

#include <cstddef>
#include <cstdint>
#include <memory>

#include "ComplexShaper.h"
#include "EpdFont.h"
#include "EpdFontData.h"
#include "EpdFontFamily.h"
#include "ShapedFontIdentity.h"

class TtfEpdFont {
 public:
  // Style roles for source slots.
  enum Style : uint8_t { Regular = 0, Bold = 1, Italic = 2, BoldItalic = 3 };

  // Configure a source file for a style role BEFORE calling load(). Regular is
  // required; the rest are optional and upgrade their style to a real design.
  // Resident: bytes borrowed. Streamed: read source borrowed.
  void addResidentSource(uint8_t style, const uint8_t* data, uint32_t len);
  void addStreamSource(uint8_t style, freeink::font::FtFont::ReadFn read, void* ctx, unsigned long fileSize);

  // Build the family at the given reader point size from the configured sources.
  // Returns false if the regular source is missing or unparseable.
  bool load(uint16_t pointSize, bool twoBit = true, size_t glyphCacheBytes = 32 * 1024, uint16_t maxGlyphs = 768);

  // Initialize as a sized variant of an existing (master) font family. Borrows
  // the master font's sources and FreeType faces (no re-parsing of font files
  // and no duplicate FT_Face allocations in memory).
  bool loadVariantOf(TtfEpdFont& master, uint16_t pointSize, bool twoBit = true, size_t glyphCacheBytes = 64 * 1024,
                     uint16_t maxGlyphs = 512);

  EpdFontFamily family() const;

  // Called only for a face whose shaped glyph IDs are about to be cached.
  // The caller must also bind the digest to a stable font/style locator.
  bool shapedFaceIdentity(uint8_t style, shapedFontIdentity::Digest& out) const;
  // Prepare a new master face from the same source generation without changing
  // this font. The caller must hold the storage lock across preparation and
  // registration, and rebuild any variants that borrow this master. Hashes
  // bracket initialization of regular and the requested style. Outputs remain
  // untouched on failure; source owners must outlive the prepared font.
  bool prepareShapedReplacement(uint8_t style, std::unique_ptr<TtfEpdFont>& replacement,
                                shapedFontIdentity::Digest& regularDigest,
                                shapedFontIdentity::Digest& styleDigest) const;
  static constexpr size_t MAX_SHAPED_VARIANTS = 8;
  // Prepare a master and every borrowed variant as one transaction. All output
  // slots must be empty; none are filled unless every replacement succeeds.
  bool prepareShapedFamily(uint8_t style, TtfEpdFont* const* variants, size_t count,
                           std::unique_ptr<TtfEpdFont>& replacement, std::unique_ptr<TtfEpdFont>* replacements,
                           shapedFontIdentity::Digest& regularDigest, shapedFontIdentity::Digest& styleDigest) const;
  // Refreshed faces must not share shaping tables through the short head hash.
  void usePrivateShapingFaces();

  // Drop cached glyphs while keeping their allocations for reuse.
  void clearCache();

  // Retry failures at a frame boundary, before text is measured and drawn.
  bool beginRenderFrame();

  // Retain complete glyphs across render scopes without growing their buffers
  // just to hold old pages. Failed glyphs are retried at a later frame.
  void finishRenderScope();

  // Heap-critical teardown (mirrors SdCardFont::releaseResidentCaches): free
  // every rebuildable cache — the byte arenas, glyph tables, and the lazy bold/
  // italic/bold-italic FreeType faces — keeping only the regular face live so
  // coverage() still answers without a reload. Everything faults back in on
  // demand. Driven by FontCacheManager::releaseSdFontCaches() before heap-hungry
  // transitions (WiFi + web server, image decode, dictionary, sleep).
  void releaseResidentCaches();

  // Optional batch pre-warm of a face (defaults to regular; styles fault lazily).
  bool build(const char* utf8, uint8_t style = 0, bool glyphTokens = false);
  bool addCoverage(const char* utf8, uint8_t style = 0, bool (*shouldYield)(const void*) = nullptr,
                   const void* context = nullptr, bool glyphTokens = false);

 private:
  // A borrowed source file (one per style role that the caller supplies).
  struct Source {
    bool present = false;
    bool streamed = false;
    bool readFailed = false;
    const uint8_t* data = nullptr;  // resident form
    uint32_t len = 0;
    freeink::font::FtFont::ReadFn read = nullptr;  // streamed form
    void* ctx = nullptr;
    unsigned long fileSize = 0;
  };

  struct Face {
    TtfEpdFont* owner = nullptr;
    freeink::font::FtFont ftStorage_;
    freeink::font::FtFont* ft = &ftStorage_;
    freeink::font::PsramVector<uint8_t> bmp;
    size_t used = 0;
    size_t cap = 0;
    uint16_t maxGlyphs = 0;
    bool twoBit = true;
    uint16_t sizePx = 0;
    uint8_t srcIndex = 0;      // which Source this face initializes from
    int weight = 400;          // design weight requested (wght axis / faux bold)
    bool wantItalic = false;   // request italic from the source (axis or oblique)
    bool inited = false;       // init attempted (lazy)
    bool ready = false;        // FreeType face live
    bool retained = false;     // entries from a previous render scope
    bool incomplete = false;   // a cached glyph needs a retry next scope
    uint8_t initFailures = 0;  // consecutive failed initFace attempts
    uint8_t initRetryDelay = 0;
    uint8_t initRetryWait = 0;
    // GSUB 'liga' resolution (fi fl ff ffi ffl), resolved once at initFace():
    // ligGid[i] is the raw glyph ID for U+FB00+i (0 = none), and ligPairs is
    // the EpdFont pair table (sorted by key) that routes applyLigatures() to
    // those presentation codepoints; faultGlyph() then rasterizes them by
    // glyph ID even when the face's cmap has no entry for them.
    uint32_t ligGid[5] = {0, 0, 0, 0, 0};
    EpdLigaturePair ligPairs[5] = {};
    uint8_t ligPairCount = 0;
    freeink::font::PsramVector<EpdGlyph> glyphs;
    freeink::font::PsramVector<uint32_t> cps;
    freeink::font::PsramVector<uint16_t> slot;
    // Kern pair cache ((left<<32)|right → 4.4 value), sorted by key. Kerning
    // resolves through FtFont (legacy 'kern' table, then the GPOS 'kern'
    // feature) once per pair, then serves from here — getKerning runs for
    // every adjacent glyph pair on every draw/measure pass.
    freeink::font::PsramVector<uint64_t> kernKeys;
    freeink::font::PsramVector<int8_t> kernVals;
    EpdFontData data{};
    EpdFont font{&data};
  };

  static const EpdGlyph* missThunk(void* ctx, uint32_t codepoint);
  static const uint8_t* bitmapThunk(void* ctx, const EpdGlyph* glyph);
  static bool coverageThunk(void* ctx, uint32_t codepoint);
  static int8_t kernThunk(void* ctx, uint32_t leftCp, uint32_t rightCp);
  static bool shapeThunk(void* ctx, const char* utf8, TextBuffer* out);
  static int32_t shapeAdvance(void* ctx, uint32_t glyph);
  static uint8_t* loadShapeTable(void* ctx, uint32_t tag, uint32_t* length);
  static bool readShapeSource(const Source& src, uint32_t offset, uint8_t* buffer, uint32_t count);
  static bool readSfntHeader(const Source& src, uint32_t* base, uint8_t (&header)[12]);
  static unsigned long sourceRead(void* ctx, unsigned long offset, unsigned char* buffer, unsigned long count);

  void resolveFaces();             // map the 4 faces onto the configured sources
  void initFace(Face& f);          // lazy: create the FT face on first use
  void setupFace(Face& f);         // wire data handlers + metrics
  void resolveLigatures(Face& f);  // query GSUB once, build ligGid/ligPairs
  const EpdGlyph* faultGlyph(Face& f, uint32_t codepoint);
  int8_t faultKern(Face& f, uint32_t leftCp, uint32_t rightCp);
  static void flushFace(Face& f);
  static bool advanceInitRetry(Face& f);

  struct FaceLock {
    FaceLock(TtfEpdFont* font, const size_t idx) : font_(font), idx_(idx) {
      while (font_ && font_->master_) font_ = font_->master_;
      if (font_ && idx_ < 4) font_->faceLocks_[idx_]++;
    }
    ~FaceLock() {
      if (font_ && idx_ < 4 && font_->faceLocks_[idx_] > 0) font_->faceLocks_[idx_]--;
    }
    FaceLock(const FaceLock&) = delete;
    FaceLock& operator=(const FaceLock&) = delete;

   private:
    TtfEpdFont* font_;
    size_t idx_;
  };

  std::unique_ptr<ComplexShaper> shapers_[4];
  bool privateShapingFaces_ = false;
  uint8_t shapingCoverage_[4] = {};
  Source sources_[4];                    // indexed by Style role
  Face faces_[4];                        // 0=regular 1=bold 2=italic 3=bold-italic
  TtfEpdFont* master_ = nullptr;         // if non-null, this is a variant borrowing master's FT faces
  uint8_t faceLocks_[4] = {0, 0, 0, 0};  // face in use by glyph fault (prevents FT_Face deinit)
  uint32_t size26_6_ = 0;                // exact 26.6 ppem (pt @150DPI), no whole-pixel rounding
  uint16_t pointSize_ = 0;
  bool loaded_ = false;
  bool pendingFrameRetry_ = false;
  bool retryDeferred_ = false;
  uint8_t glyphRetryDelay_ = 0;
  uint8_t glyphRetryWait_ = 0;
  // Set while a glyph fault runs MemoryManager::ensureFree(): the eviction
  // sink calls releaseResidentCaches() on every TTF font, and tearing down
  // the very faces mid-fault would be use-after-free.
  bool evictionLocked_ = false;
};

#endif  // CROSSPOINT_VECTOR_FONTS
