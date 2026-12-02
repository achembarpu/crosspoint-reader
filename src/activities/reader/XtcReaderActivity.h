#pragma once

#include <Xtc.h>

#include <memory>
#include <optional>
#include <string>

#include "ReaderActivity.h"
#include "components/OptionPopup.h"

class XtcReaderActivity final : public ReaderActivity {
  std::shared_ptr<Xtc> xtc;
  uint32_t currentPage = 0;
  std::optional<uint32_t> lastSavedPage;
  std::unique_ptr<OptionPopup> progressErrorPopup;
  std::unique_ptr<OptionPopup> readerMenuPopup;
  bool loadProgressError = false;

  enum class StatusBarOverlayPosition { Bottom, Top };
  struct StatusBarInfo {
    int currentPage;
    int pageCount;
    std::string title;
  };

  bool renderPage();
  void openChapterSelection();
  void openPageSelection();
  void openReaderMenu();
  void renderStatusBarOverlay(GfxRenderer& renderer, StatusBarOverlayPosition position) const;
  StatusBarInfo getStatusBarInfo() const;
  void saveProgress();
  bool loadBook() override;
  bool handleLoadFailure() override;
  std::string getBookTitle() const override { return xtc ? xtc->getTitle() : ""; }
  std::string getBookAuthor() const override { return xtc ? xtc->getAuthor() : ""; }
  std::string getBookThumbBmpPath() const override { return xtc ? xtc->getThumbBmpPath() : ""; }
  bool handleFormatInput() override;
  void renderBook() override;
  void applyInitialOrientation() override;

 public:
  explicit XtcReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                             bool allowFastInitialRefresh)
      : ReaderActivity("XtcReader", renderer, mappedInput, std::move(bookPath), allowFastInitialRefresh) {}
  ~XtcReaderActivity() override = default;

  void loop() override;
  void render(RenderLock&& lock) override;
  void prepareForQuickSettings() override;
  void openReaderMenuFromQuickSettings() override;
  bool pageTurn(bool isForward) override;
  bool skipPages(int amount) override;
  bool isAtEndOfBook() const override;
  void onReturnFromEndOfBook() override;

  ScreenshotInfo getScreenshotInfo() const override;
};
