#pragma once
#include <array>
#include <cstdint>

class GfxRenderer {
 public:
  enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };
  enum RenderMode { BW, GRAYSCALE_MSB, GRAYSCALE_LSB };
  static constexpr int width = 32, height = 24;
  std::array<uint8_t, width * height / 8> framebuffer{};
  RenderMode renderMode = GRAYSCALE_MSB;
  GfxRenderer() { framebuffer.fill(0xff); }
  uint8_t* getWriteTarget() { return framebuffer.data(); }
  int getWriteOriginY() const { return 0; }
  int getWriteRows() const { return height; }
  RenderMode getRenderMode() const { return renderMode; }
  bool grayPlanesAreAbsolute() const { return true; }
  bool imagesDitheredInBw() const { return false; }
  int getDisplayWidthBytes() const { return width / 8; }
  int getDisplayWidth() const { return width; }
  int getDisplayHeight() const { return height; }
  int getScreenWidth() const { return width; }
  int getScreenHeight() const { return height; }
  Orientation getOrientation() const { return LandscapeCounterClockwise; }
};
