#pragma once

#include <string>

#include "ReaderTextSettings.h"

struct BookTextSettings {
  ReaderTextSettings values;
  bool enabled = false;
  bool saved = false;

  // Absence is an ordinary global-mode book. An unavailable file is left alone.
  bool load(const std::string& cachePath);
  bool save(const std::string& cachePath) const;
};
