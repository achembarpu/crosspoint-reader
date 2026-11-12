#pragma once
#include <cstdint>
inline unsigned long millis() {
  static unsigned long time = 0;
  return ++time;
}
