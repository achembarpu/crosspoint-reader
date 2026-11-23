#include "TransferRecoveryActivity.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>

#include "components/UITheme.h"
#include "fontIds.h"
#include "network/BookMoveJournal.h"
#include "network/LcpInstallJournal.h"
#include "network/ProtectedFileReplacement.h"
#include "util/BookCacheUtils.h"

void TransferRecoveryActivity::onEnter() {
  Activity::onEnter();
  if (kind == Kind::BookMove)
    bookmove::pendingInfo(destination, recoveryDirectory);
  else if (kind == Kind::Lcp)
    LcpInstallJournal::pendingInfo(destination, recoveryDirectory);
  else
    ProtectedFileReplacement::pendingInfo(destination, recoveryDirectory);
  showMenu();
  requestUpdate();
}

void TransferRecoveryActivity::showMenu() {
  const char* options[4];
  int count = 0;
  options[count++] = tr(STR_RETRY);
  int usbIndex = -1;
#if FREEINK_CAP_USB_MSC
  usbIndex = count;
  options[count++] = tr(STR_USB_DRIVE);
  const char* help = tr(STR_TRANSFER_RECOVERY_HELP);
#else
  const char* help = tr(STR_TRANSFER_RECOVERY_NO_USB);
#endif
  if (kind == Kind::Lcp) help = tr(STR_LCP_RECOVERY_HELP);
  if (kind == Kind::BookMove) help = tr(STR_BOOK_MOVE_RECOVERY);
  int detailsIndex = -1;
  if (!destination.empty() && !recoveryDirectory.empty()) {
    detailsIndex = count;
    options[count++] = tr(STR_TRANSFER_RECOVERY_DETAILS);
  }
  options[count++] = tr(STR_TRANSFER_RECOVERY_RESET);
  if (resetFailed) help = tr(STR_TRANSFER_RECOVERY_FAILED);
  popup.showMessage(tr(STR_TRANSFER_RECOVERY), help, options, count, 0, [this, usbIndex, detailsIndex](int index) {
    if (index == 0)
      action = Action::Retry;
    else if (index == usbIndex)
      action = Action::Usb;
    else if (index == detailsIndex)
      action = Action::Details;
    else
      action = Action::ConfirmReset;
  });
}

void TransferRecoveryActivity::showDetails() {
  const std::string& path = showingDirectory ? recoveryDirectory : destination;
  // Escape ambiguous whitespace and backslashes; keep UTF-8 names readable.
  // The display layout may otherwise drop spaces at a wrapped line boundary.
  constexpr char hexDigits[] = "0123456789ABCDEF";
  std::string part;
  while (detailOffset < path.size()) {
    const unsigned char c = static_cast<unsigned char>(path[detailOffset]);
    const bool escape = c <= 0x20 || c == 0x7f || c == '\\';
    size_t end = detailOffset + 1;
    while (end < path.size() && (static_cast<unsigned char>(path[end]) & 0xc0) == 0x80) ++end;
    if (part.size() + (escape ? 4 : end - detailOffset) > 40) break;
    if (escape) {
      part += "\\x";
      part += hexDigits[c >> 4];
      part += hexDigits[c & 0xf];
    } else {
      part.append(path, detailOffset, end - detailOffset);
    }
    detailOffset = end;
  }
  const std::string title =
      std::string(showingDirectory ? tr(STR_TRANSFER_RECOVERY_FOLDER) : tr(STR_TRANSFER_RECOVERY_DESTINATION)) + " (" +
      std::to_string(detailPart++) + ")";
  const std::string message = std::string(tr(STR_TRANSFER_RECOVERY_HEX)) + " " + part;
  const bool last = showingDirectory && detailOffset == path.size();
  const char* options[] = {tr(STR_BACK), last ? tr(STR_DONE) : tr(STR_NEXT_PAGE)};
  popup.showMessage(title.c_str(), message.c_str(), options, 2, 1,
                    [this](int index) { action = index == 1 ? Action::NextDetails : Action::Menu; });
}

void TransferRecoveryActivity::showResetConfirmation() {
  const char* options[] = {tr(STR_CANCEL), tr(STR_TRANSFER_RECOVERY_RESET)};
  popup.showMessage(tr(STR_TRANSFER_RECOVERY_RESET),
                    kind == Kind::BookMove ? tr(STR_BOOK_MOVE_RECOVERY_CONFIRM)
                    : kind == Kind::Lcp    ? tr(STR_LCP_RECOVERY_CONFIRM)
                                           : tr(STR_TRANSFER_RECOVERY_CONFIRM),
                    options, 2, 0, [this](int index) { action = index == 1 ? Action::Reset : Action::Menu; });
}

void TransferRecoveryActivity::resetRecovery() {
  {
    RenderLock lock(*this);
    resetting = true;
  }
  requestUpdateAndWait();
  bool ok;
  {
    HalStorage::ExclusiveStorage lock;
    // A damaged record may no longer identify its book. Invalidate only
    // rebuildable files in every cache before allowing readers to start.
    if (kind == Kind::BookMove)
      ok = bookmove::discardPendingRecord();  // Manual repair owns all file and saved-state decisions.
    else
      ok = invalidateAllBookDerivedCaches() && (kind == Kind::Lcp ? LcpInstallJournal::discardPendingRecord()
                                                                  : ProtectedFileReplacement::discardPendingRecord());
  }
  if (ok) {
    ESP.restart();
    return;
  }
  {
    RenderLock lock(*this);
    resetting = false;
    resetFailed = true;
  }
  showMenu();
  requestUpdate();
}

void TransferRecoveryActivity::loop() {
  if (popup.isActive()) {
    popup.handleInput(mappedInput, [this] { requestUpdate(); });
    return;
  }
  const Action next = action;
  action = Action::None;
  switch (next) {
    case Action::Retry:
      ESP.restart();
      return;
    case Action::Usb:
#if FREEINK_CAP_USB_MSC
      activityManager.goToUsbDrive();
      return;
#else
      break;
#endif
    case Action::Details:
      showingDirectory = false;
      detailOffset = 0;
      detailPart = 1;
      showDetails();
      break;
    case Action::NextDetails:
      if (showingDirectory && detailOffset == recoveryDirectory.size()) {
        showMenu();
      } else {
        if (!showingDirectory && detailOffset == destination.size()) {
          showingDirectory = true;
          detailOffset = 0;
          detailPart = 1;
        }
        showDetails();
      }
      break;
    case Action::ConfirmReset:
      showResetConfirmation();
      break;
    case Action::Reset:
      resetRecovery();
      return;
    case Action::None:  // Dismissal by Back or tapping outside cancels.
    case Action::Menu:
      showMenu();
      break;
  }
  requestUpdate();
}

void TransferRecoveryActivity::render(RenderLock&&) {
  renderer.clearScreen();
  if (popup.processRender(renderer, mappedInput)) return;
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight}, tr(STR_TRANSFER_RECOVERY));
  if (resetting) renderer.drawCenteredText(UI_10_FONT_ID, height / 2, tr(STR_TRANSFER_RECOVERY_RESETTING));
  renderer.displayBuffer();
}
