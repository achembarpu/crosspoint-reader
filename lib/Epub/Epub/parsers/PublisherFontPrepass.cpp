#include "PublisherFontPrepass.h"

#include "../css/CssParser.h"
#include "../css/CssExactAncestors.h"
#include <expat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string_view>

namespace {
struct Budget { size_t live = 0, peak = 0; };
struct alignas(std::max_align_t) Allocation { Budget* budget; size_t size; };
std::mutex allocatorMutex;
Budget* currentBudget = nullptr;

// Expat's memory suite has no context argument. Serialize each Expat call,
// setting its budget only for that call; incremental readers may yield between
// chunks without holding this mutex or the storage lock.
struct AllocatorScope {
  std::lock_guard<std::mutex> lock{allocatorMutex};
  explicit AllocatorScope(Budget& budget) { currentBudget = &budget; }
  ~AllocatorScope() { currentBudget = nullptr; }
};

void* boundedMalloc(size_t size) {
  if (!currentBudget || size > PublisherFontPrepass::EXPAT_BUDGET - sizeof(Allocation)) return nullptr;
  const size_t total = sizeof(Allocation) + size;
  if (total > PublisherFontPrepass::EXPAT_BUDGET - currentBudget->live) return nullptr;
  auto* allocation = static_cast<Allocation*>(std::malloc(total));
  if (!allocation) return nullptr;
  allocation->budget = currentBudget;
  allocation->size = total;
  currentBudget->live += total;
  currentBudget->peak = std::max(currentBudget->peak, currentBudget->live);
  return allocation + 1;
}
void boundedFree(void* data) {
  if (!data) return;
  auto* allocation = static_cast<Allocation*>(data) - 1;
  allocation->budget->live -= allocation->size;
  std::free(allocation);
}
void* boundedRealloc(void* data, size_t size) {
  if (!data) return boundedMalloc(size);
  const auto* old = static_cast<Allocation*>(data) - 1;
  if (!currentBudget || currentBudget != old->budget) return nullptr;
  // Count both allocations until the old block is released, bounding peak
  // coexistence even when the underlying allocator cannot extend in place.
  void* next = boundedMalloc(size);
  if (!next) return nullptr;
  std::memcpy(next, data, std::min(size, old->size - sizeof(Allocation)));
  boundedFree(data);
  return next;
}
}  // namespace

struct PublisherFontPrepass::Impl {
  Impl(CssParser& css, bool focusReadingEnabled) : css(css), bold(focusReadingEnabled) {}
  CssParser& css;
  std::unique_ptr<CssExactAncestors> exact;
  Budget budget;
  XML_Parser parser = nullptr;
  std::array<CssAncestor, 16> ancestors{};
  size_t depth = 0;
  uint64_t found = 0;
  bool bold = false, italic = false;
  bool valid = true;

  void addVisual(const CssStyle& style) {
    bold |= style.hasFontWeight() && style.fontWeight == CssFontWeight::Bold;
    italic |= style.hasFontStyle() && style.fontStyle == CssFontStyle::Italic;
  }

  void addStyle(const CssStyle& style) {
    const auto* table = css.publisherFonts();
    if (!table || !style.defined.fontFamily) return;
    if (style.fontFamilyChoice) {
      for (uint8_t i = 0; i < table->choiceSize(style.fontFamilyChoice); ++i) {
        const auto family = table->choiceFamily(style.fontFamilyChoice, i);
        if (!family) break;
        if (table->selectFamily(family)) found |= uint64_t(1) << (family - 1);
      }
    } else if (table->selectFamily(style.fontFamily)) {
      found |= uint64_t(1) << (style.fontFamily - 1);
    }
  }
  static void XMLCALL start(void* raw, const XML_Char* name, const XML_Char** attributes) {
    auto& self = *static_cast<Impl*>(raw);
    std::string_view classes, id, inlineStyle;
    for (size_t i = 0; attributes && attributes[i]; i += 2) {
      if (!std::strcmp(attributes[i], "class")) classes = attributes[i + 1];
      else if (!std::strcmp(attributes[i], "id")) id = attributes[i + 1];
      else if (!std::strcmp(attributes[i], "style")) inlineStyle = attributes[i + 1];
    }
    const size_t count = self.depth <= self.ancestors.size() ? self.depth : 0;
    const auto resolve = [&](bool first, CssStyle& output) {
      if (self.exact) return self.css.resolvePublisherStyle(name, classes, id, *self.exact, self.depth, output, first);
      output = self.css.resolveStyle(name, classes, id, self.ancestors.data(), count, first);
      return true;
    };
    CssStyle resolved;
    if (!resolve(false, resolved)) {
      self.valid = false;
      XML_StopParser(self.parser, XML_FALSE);
      return;
    }
    self.addStyle(resolved);
    self.addVisual(resolved);
    if (self.css.hasFirstLetterRules()) {
      CssStyle first;
      if (!resolve(true, first)) {
        self.valid = false;
        XML_StopParser(self.parser, XML_FALSE);
        return;
      }
      self.addStyle(first);
      self.addVisual(first);
    }
    if (!inlineStyle.empty()) {
      CssStyle visual;
      if (!self.css.collectInlinePublisherFamilies(inlineStyle, self.found, &visual)) {
        self.valid = false;
        XML_StopParser(self.parser, XML_FALSE);
        return;
      }
      self.addVisual(visual);
    }
    // Match the reader's synthetic and semantic bold/italic requests. Image
    // fallback text is italic even when the image normally decodes.
    self.bold |= !std::strcmp(name, "b") || !std::strcmp(name, "strong") || !std::strcmp(name, "th") ||
                 (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && name[2] == 0);
    self.italic |= !std::strcmp(name, "i") || !std::strcmp(name, "em") ||
                   !std::strcmp(name, "img") || !std::strcmp(name, "image");
    if (self.exact) {
      if (self.exact->push(name, id, classes) != CssExactAncestors::Result::Ready) {
        self.valid = false;
        XML_StopParser(self.parser, XML_FALSE);
        return;
      }
    } else if (self.depth < self.ancestors.size()) {
      self.ancestors[self.depth] = CssParser::makeAncestor(name, classes, id);
    }
    ++self.depth;
  }
  static void XMLCALL end(void* raw, const XML_Char*) {
    auto& self = *static_cast<Impl*>(raw);
    if (self.depth) {
      --self.depth;
      if (self.exact && !self.exact->pop()) {
        self.valid = false;
        XML_StopParser(self.parser, XML_FALSE);
      }
    }
  }
  static void XMLCALL defaultHandler(void*, const XML_Char*, int) {}
};

PublisherFontPrepass::PublisherFontPrepass(CssParser& css, bool focusReadingEnabled) {
  if (!css.publisherFonts() || !css.publisherFonts()->faceCount()) {
    status_ = Status::Skipped;
    return;
  }
  impl_.reset(new (std::nothrow) Impl(css, focusReadingEnabled));
  if (!impl_) return;
  if (css.hasContextualRules()) {
    impl_->exact.reset(new (std::nothrow) CssExactAncestors);
    if (!impl_->exact) return;
  }
  AllocatorScope scope(impl_->budget);
  const XML_Memory_Handling_Suite allocator{boundedMalloc, boundedRealloc, boundedFree};
  impl_->parser = XML_ParserCreate_MM(nullptr, &allocator, nullptr);
  if (!impl_->parser) {
    impl_->exact.reset();
    return;
  }
  XML_SetUserData(impl_->parser, impl_.get());
  XML_SetElementHandler(impl_->parser, Impl::start, Impl::end);
  XML_SetDefaultHandlerExpand(impl_->parser, Impl::defaultHandler);
  status_ = Status::Active;
}

PublisherFontPrepass::~PublisherFontPrepass() {
  if (!impl_ || !impl_->parser) return;
  AllocatorScope scope(impl_->budget);
  XML_ParserFree(impl_->parser);
}

PublisherFontPrepass::Status PublisherFontPrepass::feed(const uint8_t* bytes, size_t count, bool final) {
  if (status_ != Status::Active) return status_;
  AllocatorScope scope(impl_->budget);
  if ((!bytes && count) || count > MAX_CHUNK) {
    XML_ParserFree(impl_->parser);
    impl_->parser = nullptr;
    impl_->exact.reset();
    return status_ = Status::Unavailable;
  }
  const auto result = XML_Parse(impl_->parser, reinterpret_cast<const char*>(bytes ? bytes :
                               reinterpret_cast<const uint8_t*>("")), static_cast<int>(count), final);
  if (result != XML_STATUS_OK || !impl_->valid) status_ = Status::Unavailable;
  else if (final) status_ = Status::Complete;
  if (status_ != Status::Active) {
    XML_ParserFree(impl_->parser);
    impl_->parser = nullptr;
    impl_->exact.reset();
  }
  return status_;
}

uint64_t PublisherFontPrepass::families() const {
  return status_ == Status::Complete && impl_ ? impl_->found : 0;
}
uint8_t PublisherFontPrepass::styles() const {
  if (status_ != Status::Complete || !impl_) return 0;
  return uint8_t(1 | (impl_->bold ? 2 : 0) | (impl_->italic ? 4 : 0) |
                 (impl_->bold && impl_->italic ? 8 : 0));
}
size_t PublisherFontPrepass::expatPeakBytes() const { return impl_ ? impl_->budget.peak : 0; }
size_t PublisherFontPrepass::expatLiveBytes() const { return impl_ ? impl_->budget.live : 0; }

size_t PublisherFontPrepass::ancestorRetainedBytes() const {
  return impl_ && impl_->exact ? sizeof(CssExactAncestors) + impl_->exact->capacityBytes() : 0;
}
