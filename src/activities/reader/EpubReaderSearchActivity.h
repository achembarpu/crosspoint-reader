#pragma once

#include <Epub/ReaderRenderSpec.h>
#include <I18n.h>

#include <array>
#include <memory>
#include <optional>
#include <string>

#include "activities/Activity.h"

class Epub;
class Page;
class Section;

class EpubReaderSearchActivity final : public Activity {
 public:
  static constexpr size_t QUERY_BYTES = 64;

  EpubReaderSearchActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::shared_ptr<Epub> epub,
                           const ReaderRenderSpec& spec, const std::string& query, int spine, int page, bool backward);
  ~EpubReaderSearchActivity() override;

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handleHomeGesture() override;
  bool preventAutoSleep() override { return message == StrId::STR_READER_SEARCHING; }

 private:
  void cancel();
  void advance();
  bool buildMore();
  void beginWindow();
  void resetMatcher();
  bool matchCanStartInWindow() const;
  void stop(StrId status);
  bool scanPage(const Page& page);
  bool accept(uint32_t codepoint);
  bool acceptText(const char* text, size_t bytes);

  std::shared_ptr<Epub> epub;
  ReaderRenderSpec spec;
  std::unique_ptr<Section> section;
  StrId message = StrId::STR_READER_SEARCHING;
  int spine;
  int page;
  int spineCount;
  const bool backward;
  bool needsBuild = false;
  static constexpr int FIRST_WINDOW_PAGES = 4;
  int windowSize = FIRST_WINDOW_PAGES;
  int windowStart = -1;
  int windowEnd;  // Exclusive starting page; -1 until the chapter's final page count is known.

  // KMP scans packed page words without making a page-sized text copy. Keep the
  // last query-length page numbers to resolve a phrase that crosses a page break.
  std::array<uint32_t, QUERY_BYTES> pattern{};
  std::array<uint8_t, QUERY_BYTES> prefix{};
  std::array<uint16_t, QUERY_BYTES> pages{};
  size_t querySize = 0;
  size_t matched = 0;
  size_t writeIndex = 0;
  uint32_t previousEnd = UINT32_MAX;
  bool previousSpace = true;
  std::optional<uint16_t> resultPage;
};
