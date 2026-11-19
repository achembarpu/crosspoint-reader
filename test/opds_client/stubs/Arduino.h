#pragma once
#include <cstddef>

struct ESPMock {
  size_t getMaxAllocHeap() const { return 1024 * 1024; }
};
extern ESPMock ESP;
