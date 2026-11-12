#pragma once

#include "activities/Activity.h"
#include "components/OptionPopup.h"

// Keeps normal reading and transfer screens closed until recovery succeeds.
class TransferRecoveryActivity final : public Activity {
  enum class Action { None, Retry, Usb, Details, NextDetails, ConfirmReset, Reset, Menu };
  Action action = Action::None;
  bool resetFailed = false;
  bool resetting = false;
  const bool lcpRecovery;
  OptionPopup popup;
  std::string destination;
  std::string recoveryDirectory;
  size_t detailOffset = 0;
  unsigned detailPart = 1;
  bool showingDirectory = false;

  void showMenu();
  void showDetails();
  void showResetConfirmation();
  void resetRecovery();

 public:
  TransferRecoveryActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, bool lcpRecovery = false)
      : Activity("TransferRecovery", renderer, mappedInput), lcpRecovery(lcpRecovery) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handleHomeGesture() override { return true; }
  bool allowsGlobalLightPanel() const override { return false; }
  bool preventAutoSleep() override { return true; }
};
