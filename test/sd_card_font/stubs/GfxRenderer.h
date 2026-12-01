#pragma once
#include <EpdFontFamily.h>
#include <FontVariantProvider.h>

#include <map>
class SdCardFont;
class GfxRenderer {
  std::map<int, EpdFontFamily> faces_;
  std::map<int, SdCardFont*> sd_;
  FontVariantProvider fontVariantProvider_;

 public:
  const std::map<int, EpdFontFamily>& getFontMap() const { return faces_; }
  const std::map<int, SdCardFont*>& getSdCardFonts() const { return sd_; }
  void registerSdCardFont(int id, SdCardFont* font) { sd_[id] = font; }
  void insertFont(int id, EpdFontFamily family) { faces_.emplace(id, family); }
  bool replaceSdCardFont(int id, SdCardFont* expected, SdCardFont* replacement, EpdFontFamily family) {
    auto sd = sd_.find(id);
    auto face = faces_.find(id);
    if (!replacement || sd == sd_.end() || sd->second != expected || face == faces_.end()) return false;
    face->second = family;
    sd->second = replacement;
    return true;
  }
  void removeFont(int id) {
    faces_.erase(id);
    sd_.erase(id);
  }
  void setFontVariantProvider(FontVariantProvider provider) { fontVariantProvider_ = provider; }
  bool ensureFontLoaded(int id) const {
    if (faces_.count(id)) return true;
    return fontVariantProvider_.load && fontVariantProvider_.load(fontVariantProvider_.ctx, id) && faces_.count(id);
  }
  shapedFontManifest::ResolveResult prepareShapedFace(int fontId, uint8_t style, shapedFontIdentity::Digest& out) const;
  void clearFallbackFonts() {}
  void clearSdCardFonts() { sd_.clear(); }
};
