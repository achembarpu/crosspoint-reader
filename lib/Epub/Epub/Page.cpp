#include "Page.h"

#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include <HalPerformanceTrace.h>
#endif

#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>
#include <Utf8.h>

#include <span>
#include <type_traits>

namespace {

// The section cache writes these fields in declaration order. Read the
// records directly into their checked allocations only when that layout has
// no padding and remains safe to copy as bytes.
static_assert(std::is_standard_layout_v<FootnoteEntry> && std::is_trivially_copyable_v<FootnoteEntry>);
static_assert(sizeof(FootnoteEntry) == sizeof(FootnoteEntry::number) + sizeof(FootnoteEntry::href));
static_assert(std::is_standard_layout_v<PageLink> && std::is_trivially_copyable_v<PageLink>);
static_assert(sizeof(PageLink) == sizeof(PageLink::href) + sizeof(PageLink::x) + sizeof(PageLink::y) +
                                      sizeof(PageLink::width) + sizeof(PageLink::height));

template <typename Predicate>
void renderFilteredPageElements(std::span<const std::unique_ptr<PageElement>> elements, GfxRenderer& renderer,
                                const int fontId, const int xOffset, const int yOffset, Predicate&& predicate) {
  for (const auto& element : elements) {
    if (predicate(*element)) {
      element->render(renderer, fontId, xOffset, yOffset);
    }
  }
}

bool isBorderBox(const PageElement& element) { return element.getTag() == TAG_PageBorderBox; }

void renderBoxBackgrounds(std::span<const std::unique_ptr<PageElement>> elements, GfxRenderer& renderer,
                          const int xOffset, const int yOffset) {
  for (const auto& element : elements) {
    if (isBorderBox(*element)) {
      static_cast<const PageBorderBox&>(*element).renderBackground(renderer, xOffset, yOffset);
    }
  }
}

// Draws one border edge as a strip along a box side.
void drawBorderEdge(const GfxRenderer& renderer, const int x, const int y, const int length, const CssBorderSide& side,
                    const bool horizontal) {
  const int thickness = side.width;
  const auto strip = [&](const int offset, const int along, const int span, const int depth) {
    if (horizontal) {
      renderer.fillRect(x + along, y + offset, span, depth, true);
    } else {
      renderer.fillRect(x + offset, y + along, depth, span, true);
    }
  };
  switch (side.style) {
    case CssBorderStyle::Double:
      if (thickness >= 3) {
        const int line = std::max(1, thickness / 3);
        strip(0, 0, length, line);
        strip(thickness - line, 0, length, line);
        return;
      }
      break;
    case CssBorderStyle::Dotted:
    case CssBorderStyle::Dashed: {
      const int dash = side.style == CssBorderStyle::Dotted ? thickness : std::max(3, thickness * 3);
      const int gap = side.style == CssBorderStyle::Dotted ? std::max(2, thickness) : std::max(2, thickness * 2);
      for (int along = 0; along < length; along += dash + gap)
        strip(0, along, std::min(dash, length - along), thickness);
      return;
    }
    default:
      break;
  }
  strip(0, 0, length, thickness);
}

}  // namespace

// Cached ruby-free lines can share one allocation for the element and block.
class InlineCachedPageLine final : public PageLine {
 public:
  TextBlock content;
  InlineCachedPageLine(int16_t x, int16_t y) : PageLine(nullptr, x, y) {}
  const TextBlock* getBlock() const override { return &content; }
};

bool Page::hasDisplayForms() const {
  for (const auto& element : elements) {
    if (element->getTag() == TAG_PageLine && static_cast<const PageLine&>(*element).getBlock()->hasDisplayForms())
      return true;
  }
  return false;
}

bool Page::visitDisplayFaces(const int sectionFontId, const TextBlock::ShapedFaceVisitor visitor, void* context) const {
  if (!visitor) return false;
  for (const auto& element : elements) {
    if (element->getTag() == TAG_PageLine &&
        !static_cast<const PageLine&>(*element).getBlock()->visitDisplayFaces(sectionFontId, visitor, context))
      return false;
  }
  return true;
}

bool Page::visitShapedFaces(const int sectionFontId, const TextBlock::ShapedFaceVisitor visitor, void* context) const {
  if (!visitor) return false;
  for (const auto& element : elements) {
    if (element->getTag() == TAG_PageLine &&
        !static_cast<const PageLine&>(*element).getBlock()->visitShapedFaces(sectionFontId, visitor, context))
      return false;
  }
  return true;
}

void PageLine::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  getBlock()->render(renderer, fontId, xPos + xOffset, yPos + yOffset);
}

bool PageLine::serialize(HalFile& file) { return serialize(file, false); }

bool PageLine::serialize(HalFile& file, bool allowDisplay) {
  const int16_t positions[] = {xPos, yPos};
  return file.write(positions, sizeof(positions)) == sizeof(positions) && getBlock()->serialize(file, allowDisplay);
}

std::unique_ptr<PageLine> PageLine::deserialize(HalFile& file, bool* pageHasRuby, bool allowDisplay) {
  int16_t positions[2];
  if (file.read(positions, sizeof(positions)) != sizeof(positions)) return nullptr;

  auto inlineLine =
      (!pageHasRuby || !*pageHasRuby) ? makeUniqueNoThrow<InlineCachedPageLine>(positions[0], positions[1]) : nullptr;
  if (inlineLine) {
    size_t consumed = 0;
    const auto result = TextBlock::deserializeInto(file, inlineLine->content, consumed, false, allowDisplay);
    switch (result) {
      case TextBlock::DecodeResult::Success:
        return inlineLine;
      case TextBlock::DecodeResult::Invalid:
        return nullptr;
      case TextBlock::DecodeResult::NeedsSeparate:
        if (pageHasRuby) *pageHasRuby = true;
        break;
      case TextBlock::DecodeResult::NoMemory:
        break;
    }
    // The larger combined allocation can leave too little room for the arena.
    // Ruby also uses the old order, before its unchecked vector allocation.
    inlineLine.reset();
    const size_t end = file.position();
    if (end < consumed || !file.seek(end - consumed)) return nullptr;
  }

  auto tb = TextBlock::deserialize(file, allowDisplay);
  if (!tb) {
    LOG_ERR("PGE", "Deserialization failed: null TextBlock");
    return nullptr;
  }
  if (pageHasRuby && tb->hasRuby()) *pageHasRuby = true;

  auto line = makeUniqueNoThrow<PageLine>(std::move(tb), positions[0], positions[1]);
  if (!line) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate PageLine");
    return nullptr;
  }
  return line;
}

void PageImage::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  // Images don't use fontId or text rendering
  imageBlock->render(renderer, xPos + xOffset, yPos + yOffset);
}

void PageImage::renderPlaceholder(GfxRenderer& renderer, const int xOffset, const int yOffset) const {
  imageBlock->renderPlaceholder(renderer, xPos + xOffset, yPos + yOffset);
}

bool PageImage::serialize(HalFile& file) {
  const int16_t positions[] = {xPos, yPos};
  return file.write(positions, sizeof(positions)) == sizeof(positions) && imageBlock->serialize(file);
}

std::unique_ptr<PageImage> PageImage::deserialize(HalFile& file, const std::string& cacheRoot) {
  int16_t positions[2];
  if (file.read(positions, sizeof(positions)) != sizeof(positions)) return nullptr;

  auto ib = ImageBlock::deserialize(file, cacheRoot);
  if (!ib) {
    LOG_ERR("PGE", "Deserialization failed: null ImageBlock");
    return nullptr;
  }
  auto image = makeUniqueNoThrow<PageImage>(std::move(ib), positions[0], positions[1]);
  if (!image) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate PageImage");
    return nullptr;
  }
  return image;
}

void PageHorizontalRule::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  (void)fontId;
  if (width == 0 || thickness == 0) {
    return;
  }

  renderer.drawLine(xPos + xOffset, yPos + yOffset, xPos + xOffset + width - 1, yPos + yOffset, thickness, true);
}

bool PageHorizontalRule::serialize(HalFile& file) {
  return serialization::tryWritePod(file, xPos) && serialization::tryWritePod(file, yPos) &&
         serialization::tryWritePod(file, width) && serialization::tryWritePod(file, thickness);
}

std::unique_ptr<PageHorizontalRule> PageHorizontalRule::deserialize(HalFile& file) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  uint16_t width = 0;
  uint8_t thickness = 0;
  if (!serialization::tryReadPod(file, xPos) || !serialization::tryReadPod(file, yPos) ||
      !serialization::tryReadPod(file, width) || !serialization::tryReadPod(file, thickness))
    return nullptr;

  if (width == 0 || thickness == 0) {
    LOG_ERR("PGE", "Deserialization failed: invalid horizontal rule metadata (width=%u thickness=%u)", width,
            thickness);
    return nullptr;
  }

  auto rule = makeUniqueNoThrow<PageHorizontalRule>(width, thickness, xPos, yPos);
  if (!rule) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate PageHorizontalRule");
    return nullptr;
  }
  return rule;
}

PageDropCap::PageDropCap(const int32_t fontId, const uint16_t scale256, const EpdFontFamily::Style style,
                         const char* utf8, const int16_t xPos, const int16_t yPos)
    : PageElement(xPos, yPos), fontId(fontId), scale256(scale256), style(style) {
  strncpy(text, utf8, MAX_TEXT_BYTES);
}

void PageDropCap::render(GfxRenderer& renderer, const int sectionFontId, const int xOffset, const int yOffset) {
  // A sized variant that can no longer be loaded draws from the section font instead.
  const int drawFontId = renderer.ensureFontLoaded(fontId) ? fontId : sectionFontId;
  int x = xPos + xOffset;
  const auto* cursor = reinterpret_cast<const unsigned char*>(text);
  while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
    x += renderer.drawScaledCodepoint(drawFontId, cp, style, x, yPos + yOffset, scale256);
  }
}

bool PageDropCap::serialize(HalFile& file) {
  const auto length = static_cast<uint8_t>(strnlen(text, MAX_TEXT_BYTES));
  return serialization::tryWritePod(file, xPos) && serialization::tryWritePod(file, yPos) &&
         serialization::tryWritePod(file, fontId) && serialization::tryWritePod(file, scale256) &&
         serialization::tryWritePod(file, static_cast<uint8_t>(style)) && serialization::tryWritePod(file, length) &&
         file.write(text, length) == length;
}

std::unique_ptr<PageDropCap> PageDropCap::deserialize(HalFile& file) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  int32_t fontId = 0;
  uint16_t scale256 = 0;
  uint8_t style = 0;
  uint8_t length = 0;
  if (!serialization::tryReadPod(file, xPos) || !serialization::tryReadPod(file, yPos) ||
      !serialization::tryReadPod(file, fontId) || !serialization::tryReadPod(file, scale256) ||
      !serialization::tryReadPod(file, style) || !serialization::tryReadPod(file, length))
    return nullptr;
  char text[MAX_TEXT_BYTES + 1] = {};
  if (length == 0 || length > MAX_TEXT_BYTES || scale256 == 0 || file.read(text, length) != length) {
    LOG_ERR("PGE", "Deserialization failed: invalid drop cap");
    return nullptr;
  }
  auto dropCap =
      makeUniqueNoThrow<PageDropCap>(fontId, scale256, static_cast<EpdFontFamily::Style>(style), text, xPos, yPos);
  if (!dropCap) LOG_ERR("PGE", "Deserialization failed: could not allocate PageDropCap");
  return dropCap;
}

void PageBorderBox::renderBackground(GfxRenderer& renderer, const int xOffset, const int yOffset) const {
  // The B/W base already contains the fill when grayscale is an overlay.
  if (shaded && (renderer.getRenderMode() == GfxRenderer::BW || renderer.grayPlanesAreAbsolute())) {
    renderer.fillRectDither(xPos + xOffset, yPos + yOffset, width, height, Color::LightGray);
  }
}

void PageBorderBox::render(GfxRenderer& renderer, const int, const int xOffset, const int yOffset) {
  const int x = xPos + xOffset;
  const int y = yPos + yOffset;
  const CssBorderSide& top = sides[0];
  const CssBorderSide& right = sides[1];
  const CssBorderSide& bottom = sides[2];
  const CssBorderSide& left = sides[3];
  if (top.visible()) drawBorderEdge(renderer, x, y, width, top, true);
  if (bottom.visible()) drawBorderEdge(renderer, x, y + height - bottom.width, width, bottom, true);
  if (left.visible()) drawBorderEdge(renderer, x, y, height, left, false);
  if (right.visible()) drawBorderEdge(renderer, x + width - right.width, y, height, right, false);
}

bool PageBorderBox::serialize(HalFile& file) {
  if (!serialization::tryWritePod(file, xPos) || !serialization::tryWritePod(file, yPos) ||
      !serialization::tryWritePod(file, width) || !serialization::tryWritePod(file, height))
    return false;
  for (const CssBorderSide& side : sides) {
    if (!serialization::tryWritePod(file, side.width) ||
        !serialization::tryWritePod(file, static_cast<uint8_t>(side.style)))
      return false;
  }
  return serialization::tryWritePod(file, shaded);
}

std::unique_ptr<PageBorderBox> PageBorderBox::deserialize(HalFile& file) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  CssBorderSide sides[4];
  uint8_t shaded = 0;
  if (!serialization::tryReadPod(file, xPos) || !serialization::tryReadPod(file, yPos) ||
      !serialization::tryReadPod(file, width) || !serialization::tryReadPod(file, height))
    return nullptr;
  for (CssBorderSide& side : sides) {
    uint8_t style = 0;
    if (!serialization::tryReadPod(file, side.width) || !serialization::tryReadPod(file, style)) return nullptr;
    if (style > static_cast<uint8_t>(CssBorderStyle::Dashed)) {
      LOG_ERR("PGE", "Deserialization failed: invalid border style %u", style);
      return nullptr;
    }
    side.style = static_cast<CssBorderStyle>(style);
  }
  if (!serialization::tryReadPod(file, shaded) || shaded > 1 || width == 0 || height == 0) {
    LOG_ERR("PGE", "Deserialization failed: empty border box");
    return nullptr;
  }
  auto box = makeUniqueNoThrow<PageBorderBox>(width, height, sides, shaded, xPos, yPos);
  if (!box) LOG_ERR("PGE", "Deserialization failed: could not allocate PageBorderBox");
  return box;
}

// Backgrounds precede every border, including borders inside shaded containers.
void Page::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) const {
#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
  HalPerformanceTrace::StageScope performanceStage(HalPerformanceTrace::Io::PageDraw);
#endif
  renderBoxBackgrounds(elements, renderer, xOffset, yOffset);
  renderFilteredPageElements(elements, renderer, fontId, xOffset, yOffset, isBorderBox);
  renderFilteredPageElements(elements, renderer, fontId, xOffset, yOffset,
                             [](const PageElement& element) { return !isBorderBox(element); });
}

void Page::renderImages(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) const {
  renderFilteredPageElements(elements, renderer, fontId, xOffset, yOffset,
                             [](const PageElement& element) { return element.getTag() == TAG_PageImage; });
}

void Page::renderWithImagePlaceholders(GfxRenderer& renderer, const int fontId, const int xOffset,
                                       const int yOffset) const {
  renderBoxBackgrounds(elements, renderer, xOffset, yOffset);
  renderFilteredPageElements(elements, renderer, fontId, xOffset, yOffset, isBorderBox);
  for (const auto& element : elements) {
    if (isBorderBox(*element)) continue;
    if (element->getTag() == TAG_PageImage) {
      static_cast<const PageImage&>(*element).renderPlaceholder(renderer, xOffset, yOffset);
    } else {
      element->render(renderer, fontId, xOffset, yOffset);
    }
  }
}

bool Page::serialize(HalFile& file, bool allowDisplay) const {
  const uint16_t count = elements.size();
  if (!serialization::tryWritePod(file, count)) return false;

  for (const auto& el : elements) {
    if (!serialization::tryWritePod(file, static_cast<uint8_t>(el->getTag()))) return false;

    const bool written = el->getTag() == TAG_PageLine ? static_cast<PageLine*>(el.get())->serialize(file, allowDisplay)
                                                      : el->serialize(file);
    if (!written) return false;
  }

  // Serialize footnotes (clamp to MAX_FOOTNOTES_PER_PAGE to match addFootnote/deserialize limits)
  const uint16_t fnCount = std::min<uint16_t>(footnotes.size(), MAX_FOOTNOTES_PER_PAGE);
  if (!serialization::tryWritePod(file, fnCount)) return false;
  for (uint16_t i = 0; i < fnCount; i++) {
    const auto& fn = footnotes[i];
    if (file.write(fn.number, sizeof(fn.number)) != sizeof(fn.number) ||
        file.write(fn.href, sizeof(fn.href)) != sizeof(fn.href)) {
      LOG_ERR("PGE", "Failed to write footnote");
      return false;
    }
  }

  const uint16_t linkCount = std::min<uint16_t>(links.size(), MAX_LINKS_PER_PAGE);
  if (!serialization::tryWritePod(file, linkCount)) return false;
  for (uint16_t i = 0; i < linkCount; i++) {
    const auto& link = links[i];
    if (file.write(link.href, sizeof(link.href)) != sizeof(link.href)) {
      LOG_ERR("PGE", "Failed to write link %u", i);
      return false;
    }
    const int16_t geometry[] = {link.x, link.y, link.width, link.height};
    if (file.write(geometry, sizeof(geometry)) != sizeof(geometry)) return false;
  }

  return true;
}

std::optional<PageRecoveryPosition> Page::deserializeRecoveryPosition(HalFile& file, const std::string& cacheRoot,
                                                                      uint32_t visibleTextOffset) {
  auto page = deserialize(file, cacheRoot, true);
  if (!page) return std::nullopt;
  return page->recoveryPosition(visibleTextOffset);
}

std::optional<PageRecoveryPosition> Page::recoveryPosition(uint32_t visibleTextOffset) const {
  PageRecoveryPosition result{visibleTextOffset, false, std::nullopt};
  for (const auto& element : elements) {
    if (element->getTag() == TAG_PageBorderBox || element->getTag() == TAG_PageHorizontalRule) continue;
    if (element->getTag() == TAG_PageImage) {
      result.startsWithImage = true;
      result.image = static_cast<const PageImage&>(*element).getImageBlock().getSourcePosition();
      // A page number alone cannot recover an old image without its source position.
      if (!result.image) return std::nullopt;
    }
    break;
  }
  return result;
}

std::unique_ptr<Page> Page::deserialize(HalFile& file, const std::string& cacheRoot, bool allowDisplay) {
  auto page = makeUniqueNoThrow<Page>();
  if (!page) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate Page");
    return nullptr;
  }

  uint16_t count = 0;
  if (!serialization::tryReadPod(file, count)) return nullptr;

  // The SD count is untrusted. Reserve enough for an ordinary page and
  // grow only as we successfully decode more elements.
  static constexpr uint16_t RESERVE_CAP = 256;
  if (!page->elements.tryReserve(std::min(count, RESERVE_CAP))) return nullptr;

  bool pageHasRuby = false;
  for (uint16_t i = 0; i < count; i++) {
    uint8_t tag = 0;
    if (!serialization::tryReadPod(file, tag)) return nullptr;

    std::unique_ptr<PageElement> element;
    switch (tag) {
      case TAG_PageLine:
        element = PageLine::deserialize(file, &pageHasRuby, allowDisplay);
        break;
      case TAG_PageImage:
        element = PageImage::deserialize(file, cacheRoot);
        break;
      case TAG_PageHorizontalRule:
        element = PageHorizontalRule::deserialize(file);
        break;
      case TAG_PageDropCap:
        element = PageDropCap::deserialize(file);
        break;
      case TAG_PageBorderBox:
        element = PageBorderBox::deserialize(file);
        break;
      default:
        LOG_ERR("PGE", "Deserialization failed: Unknown tag %u", tag);
        return nullptr;
    }
    if (!element || !page->elements.tryPushBack(std::move(element))) return nullptr;
  }

  // Deserialize footnotes
  uint16_t fnCount = 0;
  if (!serialization::tryReadPod(file, fnCount)) return nullptr;
  if (fnCount > MAX_FOOTNOTES_PER_PAGE) {
    LOG_ERR("PGE", "Invalid footnote count %u", fnCount);
    return nullptr;
  }
  if (!page->footnotes.tryResize(fnCount)) return nullptr;
  const size_t footnoteBytes = fnCount * sizeof(FootnoteEntry);
  if (footnoteBytes && file.read(page->footnotes.data(), footnoteBytes) != static_cast<int>(footnoteBytes)) {
    LOG_ERR("PGE", "Failed to read footnotes");
    return nullptr;
  }
  for (auto& entry : page->footnotes) {
    entry.number[sizeof(entry.number) - 1] = '\0';
    entry.href[sizeof(entry.href) - 1] = '\0';
  }

  uint16_t linkCount = 0;
  if (!serialization::tryReadPod(file, linkCount)) return nullptr;
  if (linkCount > MAX_LINKS_PER_PAGE) {
    LOG_ERR("PGE", "Invalid link count %u", linkCount);
    return nullptr;
  }
  if (!page->links.tryResize(linkCount)) return nullptr;
  const size_t linkBytes = linkCount * sizeof(PageLink);
  if (linkBytes && file.read(page->links.data(), linkBytes) != static_cast<int>(linkBytes)) {
    LOG_ERR("PGE", "Failed to read page links");
    return nullptr;
  }
  for (auto& link : page->links) {
    link.href[sizeof(link.href) - 1] = '\0';
    if (link.href[0] == '\0' || link.width <= 0 || link.height <= 0) {
      LOG_ERR("PGE", "Invalid link geometry");
      return nullptr;
    }
  }

  return page;
}
