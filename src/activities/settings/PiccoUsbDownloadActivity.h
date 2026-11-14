#pragma once

#include "activities/Activity.h"
#include "components/UiAppHost.h"

class PiccoUsbDownloadActivity final : public Activity, private UiAppHost {
 public:
  PiccoUsbDownloadActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("PiccoUsbDownload", renderer, mappedInput), UiAppHost(renderer) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&& lock) override;

 private:
  enum class State { Entering, Busy, Failed };
  State state = State::Entering;
  static void screen(UiScreen& screen, void* user);
  void buildScreen(UiScreen& screen) const;
};
