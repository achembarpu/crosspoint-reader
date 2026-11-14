#include "PiccoBackupActivity.h"

#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <I18n.h>

#include "MappedInputManager.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

void PiccoBackupActivity::onEnter() {
  Activity::onEnter();
  resetUi();
  app.setScreen(&PiccoBackupActivity::screen, this);
  requestUpdate();
}

void PiccoBackupActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) finish();
}

void PiccoBackupActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 tr(STR_PREPARE_USB_BACKUP));
  renderUi();
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::FULL_REFRESH);
}

void PiccoBackupActivity::screen(UiScreen& screen, void* user) {
  static_cast<PiccoBackupActivity*>(user)->buildScreen(screen);
}

void PiccoBackupActivity::buildScreen(UiScreen& screen) const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), static_cast<int16_t>(metrics.contentSidePadding),
      static_cast<int16_t>(metrics.buttonHintsHeight), static_cast<int16_t>(metrics.contentSidePadding)});

  auto instructions = screen.theme().smallText;
  instructions.align = fui::TextAlign::Center;
  instructions.maxLines = 5;
  auto notice = instructions;
  notice.bold = true;
  notice.maxLines = 4;

  const fui::Rect body = screen.body();
  const char* text = tr(STR_USB_BACKUP_INSTRUCTIONS);
  const char* warning = tr(STR_USB_BACKUP_MODE_NOTICE);
  const int16_t textHeight = fui::measureWrappedText(screen.target(), text, instructions, body.width).height;
  const int16_t noticeHeight = fui::measureWrappedText(screen.target(), warning, notice, body.width).height;
  const int16_t gap = screen.theme().spaceMd;
  const int16_t totalHeight = static_cast<int16_t>(textHeight + gap + noticeHeight);
  if (body.height > totalHeight) screen.spacer(static_cast<int16_t>((body.height - totalHeight) / 2));
  screen.target().text(screen.takeTop(textHeight, gap), text, instructions);
  screen.target().text(screen.takeTop(noticeHeight), warning, notice);
}
