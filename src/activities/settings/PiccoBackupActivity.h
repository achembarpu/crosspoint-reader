#pragma once

#include "activities/Activity.h"
#include "components/UiAppHost.h"

// A retained instruction screen; the host performs the separate ROM reset.
class PiccoBackupActivity final : public Activity, private UiAppHost {
 public:
  PiccoBackupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("PiccoBackup", renderer, mappedInput), UiAppHost(renderer) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  static void screen(UiScreen& screen, void* user);
  void buildScreen(UiScreen& screen) const;
};
