#include "EpubReaderSearchActivity.h"

#include <Epub.h>
#include <Epub/Page.h>
#include <Epub/Section.h>
#include <GfxRenderer.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cstring>
#include <numeric>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace {
uint32_t fold(const uint32_t cp) {
  if ((cp >= '\t' && cp <= '\r') || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 ||
      cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000) {
    return ' ';
  }
  return utf8SmallCapsUpper(cp);
}
}  // namespace

EpubReaderSearchActivity::EpubReaderSearchActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                   std::shared_ptr<Epub> epub, const ReaderRenderSpec& spec,
                                                   const std::string& query, const int spine, const int page,
                                                   const bool backward)
    : Activity("EpubReaderSearch", renderer, mappedInput),
      epub(std::move(epub)),
      spec(spec),
      spine(spine),
      page(page),
      spineCount(this->epub->getSpineItemsCount()),
      backward(backward),
      windowEnd(backward ? page : -1) {
  if (backward && page == 0) {
    --this->spine;
    windowEnd = -1;
  }
  const auto composed = utf8ComposeNfc(query);
  auto* cursor = reinterpret_cast<const unsigned char*>(composed.c_str());
  while (*cursor && querySize < pattern.size()) {
    const uint32_t cp = fold(utf8NextCodepoint(&cursor));
    if (cp == ' ' && (querySize == 0 || pattern[querySize - 1] == ' ')) continue;
    pattern[querySize++] = cp;
  }
  if (querySize > 0 && pattern[querySize - 1] == ' ') --querySize;
  for (size_t i = 1, equal = 0; i < querySize; ++i) {
    while (equal > 0 && pattern[equal] != pattern[i]) equal = prefix[equal - 1];
    if (pattern[equal] == pattern[i]) ++equal;
    prefix[i] = static_cast<uint8_t>(equal);
  }
}

EpubReaderSearchActivity::~EpubReaderSearchActivity() = default;

void EpubReaderSearchActivity::onEnter() {
  Activity::onEnter();
  if (querySize == 0) message = StrId::STR_READER_SEARCH_EMPTY;
  requestUpdateAndWait();
}

void EpubReaderSearchActivity::cancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

bool EpubReaderSearchActivity::handleHomeGesture() {
  cancel();
  return true;
}

void EpubReaderSearchActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    cancel();
    return;
  }
  if (message != StrId::STR_READER_SEARCHING) return;

  RenderLock lock(RenderLock::Mode::Try);
  if (lock.ownsLock()) advance();
}

void EpubReaderSearchActivity::stop(const StrId status) {
  section.reset();
  message = status;
  requestUpdate();
}

void EpubReaderSearchActivity::advance() {
  if (spine < 0 || spine >= spineCount) {
    stop(StrId::STR_READER_SEARCH_NO_MATCH);
    return;
  }
  if (!section) {
    section = makeUniqueNoThrow<Section>(epub, spine, renderer);
    const auto loaded = section ? section->loadSectionFile(spec) : sectionCache::LoadResult::Unavailable;
    if (loaded == sectionCache::LoadResult::Unavailable) {
      stop(StrId::STR_READER_SEARCH_FAILED);
      return;
    }
    needsBuild = loaded == sectionCache::LoadResult::Rebuild || section->isPartial();
  }
  if (backward && windowStart < 0) {
    if (windowEnd < 0) {
      if (buildMore()) return;
      windowEnd = section->pageCount;
    }
    beginWindow();
  }
  if (!backward || page < windowEnd || matchCanStartInWindow()) {
    if (page < section->pageCount) {
      const auto decoded = section->loadPage(page);
      if (!decoded) {
        section->stopBuildAfterReadFailure();
        stop(StrId::STR_READER_SEARCH_FAILED);
        return;
      }
      if (!scanPage(*decoded)) {
        stop(StrId::STR_READER_SEARCH_FAILED);
        return;
      }
      ++page;
      if (backward || !resultPage) return;
    } else if (buildMore()) {
      return;
    }
  }

  if (resultPage) {
    ProgressChangeResult location;
    location.spineIndex = spine;
    location.page = *resultPage;
    setResult(std::move(location));
    finish();
    return;
  }
  if (backward && windowStart > 0) {
    windowEnd = windowStart;
    windowSize *= 2;
    beginWindow();
    return;
  }

  section.reset();
  spine += backward ? -1 : 1;
  page = 0;
  windowSize = FIRST_WINDOW_PAGES;
  windowStart = windowEnd = -1;
  resetMatcher();
}

bool EpubReaderSearchActivity::buildMore() {
  if (section->isBuilding()) {
    const auto started = static_cast<uint32_t>(millis());
    const auto yield = [](const void* started) {
      return static_cast<uint32_t>(millis()) - *static_cast<const uint32_t*>(started) >= 12;
    };
    if (!section->buildSomeMore(1, yield, &started)) stop(StrId::STR_READER_SEARCH_FAILED);
    return true;
  }
  if (!needsBuild) return false;
  GfxRenderer::FrameBufferLoan loan(renderer);
  needsBuild = false;
  if (!section->startBuild(spec)) {
    loan.end();
    stop(StrId::STR_READER_SEARCH_FAILED);
  }
  return true;
}

void EpubReaderSearchActivity::beginWindow() {
  // Read each window in text order so normalization and page-spanning matches
  // use the same matcher in both directions. Work outwards from the origin.
  windowStart = std::max(0, windowEnd - windowSize);
  page = windowStart;
  resetMatcher();
}

void EpubReaderSearchActivity::resetMatcher() {
  matched = 0;
  writeIndex = 0;
  previousEnd = UINT32_MAX;
  previousSpace = true;
}

bool EpubReaderSearchActivity::matchCanStartInWindow() const {
  return matched != 0 && pages[(writeIndex + querySize - matched) % querySize] < windowEnd;
}

bool EpubReaderSearchActivity::accept(const uint32_t codepoint) {
  if (codepoint == 0xAD) return false;  // A soft hyphen only marks a line break.
  const uint32_t cp = fold(codepoint);
  if (cp == ' ' && previousSpace) return false;
  previousSpace = cp == ' ';
  pages[writeIndex] = static_cast<uint16_t>(page);
  writeIndex = (writeIndex + 1) % querySize;
  while (matched > 0 && pattern[matched] != cp) matched = prefix[matched - 1];
  if (pattern[matched] == cp) ++matched;
  if (matched == querySize) {
    if (!backward || pages[writeIndex] < windowEnd) resultPage = pages[writeIndex];
    if (!backward) return true;
    matched = prefix[matched - 1];
  }
  // Only read past the window to finish a phrase that started inside it.
  return backward && page >= windowEnd && !matchCanStartInWindow();
}

bool EpubReaderSearchActivity::acceptText(const char* text, const size_t bytes) {
  auto* cursor = reinterpret_cast<const unsigned char*>(text);
  const auto* end = cursor + bytes;
  while (cursor < end && *cursor) {
    if (accept(utf8NextCodepoint(&cursor))) return true;
  }
  return false;
}

bool EpubReaderSearchActivity::scanPage(const Page& decoded) {
  for (const auto& element : decoded.elements) {
    if (element->getTag() == TAG_PageDropCap) {
      const auto* text = static_cast<const PageDropCap&>(*element).getText();
      if (accept(' ') || acceptText(text, strlen(text))) return true;
      continue;
    }
    if (element->getTag() != TAG_PageLine) continue;
    const auto* block = static_cast<const PageLine&>(*element).getBlock();
    const uint16_t count = block->wordCount();
    std::unique_ptr<uint16_t[]> order;
    // The usual LTR path needs no scratch storage. A line with reordered bidi
    // runs is stored in visual order, so recover logical order from source offsets.
    for (uint16_t i = 1; i < count; ++i) {
      if (block->wordSourceRange(i - 1).start <= block->wordSourceRange(i).start) continue;
      order = makeUniqueNoThrow<uint16_t[]>(count);
      if (!order) return false;
      std::iota(order.get(), order.get() + count, 0);
      std::sort(order.get(), order.get() + count, [block](const uint16_t a, const uint16_t b) {
        const auto startA = block->wordSourceRange(a).start;
        const auto startB = block->wordSourceRange(b).start;
        return startA == startB ? a < b : startA < startB;
      });
      break;
    }
    for (uint16_t index = 0; index < count; ++index) {
      const uint16_t i = order ? order[index] : index;
      const auto range = block->wordSourceRange(i);
      if ((block->wordStartsParagraph(i) || range.start != previousEnd) && accept(' ')) return true;
      const auto* word = block->wordText(i);
      size_t bytes = block->wordTextLen(i);
      if (bytes > 0 && block->wordHasDiscretionaryHyphen(i) && word[bytes - 1] == '-') --bytes;
      if (acceptText(word, bytes)) return true;
      previousEnd = range.end;
    }
  }
  return true;
}

void EpubReaderSearchActivity::render(RenderLock&&) {
  renderer.clearScreen();
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, true, false), tr(STR_READER_FIND_IN_BOOK));
  renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2, I18N.get(message));
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
