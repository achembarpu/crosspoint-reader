#pragma once

#include <cstdlib>

extern "C" {
void* fiFontMalloc(size_t size);
inline void* fiFontRealloc(void* ptr, size_t size) { return std::realloc(ptr, size); }
void fiFontFree(void* ptr);
}
