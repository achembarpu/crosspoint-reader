#include "PiccoUsbDownloadActivity.h"

#include <HalDisplay.h>
#include <I18n.h>
#include <Logging.h>

#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include "util/PiccoDiagnostics.h"
#endif

#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "images/Logo120.h"

namespace fui = freeink::ui;

void PiccoUsbDownloadActivity::onEnter() {
  Activity::onEnter();
  {
    RenderLock lock(*this);
    resetUi();
    app.setScreen(&PiccoUsbDownloadActivity::screen, this);
  }
  // Wait for the full e-ink update before the ROM takes over the processor.
  requestUpdateAndWait();
#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
  const auto result = picco_diagnostics::restartToUsbDownload();
  {
    RenderLock lock(*this);
    state = result == picco_diagnostics::UsbRestartResult::Busy ? State::Busy : State::Failed;
  }
#else
  LOG_INF("PICCO", "Simulated USB download request");
  {
    RenderLock lock(*this);
    state = State::Failed;
  }
#endif
  requestUpdate();
}

void PiccoUsbDownloadActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) finish();
}

void PiccoUsbDownloadActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 tr(STR_USB_DOWNLOAD_MODE));
  renderUi();
  if (state != State::Entering) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
  renderer.displayBuffer(HalDisplay::FULL_REFRESH);
}

void PiccoUsbDownloadActivity::screen(UiScreen& screen, void* user) {
  static_cast<PiccoUsbDownloadActivity*>(user)->buildScreen(screen);
}

void PiccoUsbDownloadActivity::buildScreen(UiScreen& screen) const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), static_cast<int16_t>(metrics.contentSidePadding),
      static_cast<int16_t>(metrics.buttonHintsHeight), static_cast<int16_t>(metrics.contentSidePadding)});

  auto textStyle = screen.theme().smallText;
  textStyle.align = fui::TextAlign::Center;
  textStyle.maxLines = 5;
  const char* message = state == State::Entering ? tr(STR_USB_DOWNLOAD_HINT)
                        : state == State::Busy   ? tr(STR_USB_DOWNLOAD_BUSY)
                                                 : tr(STR_USB_DOWNLOAD_FAILED);
  const fui::Rect body = screen.body();
  const int16_t height = fui::measureWrappedText(screen.target(), message, textStyle, body.width).height;
  const int16_t gap = screen.theme().spaceMd;
  const int16_t total = static_cast<int16_t>(120 + gap + 32 + gap + height);
  if (body.height > total) screen.spacer(static_cast<int16_t>((body.height - total) / 2));
  const fui::Rect logo = screen.takeTop(120, gap);
  renderer.drawImage(Logo120, logo.x + (logo.width - 120) / 2, logo.y, 120, 120);
  screen.target().bitmap(screen.takeTop(32, gap), fui::bitmapFromIcon(icon_usb_32), fui::BitmapMode::Center);
  screen.target().text(screen.takeTop(height), message, textStyle);
}
