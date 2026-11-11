#include <algorithm>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <utility>
#include "Utf8.h"

struct alignas(std::max_align_t) Header { size_t size; };
static size_t live = 0, peak = 0, allocations = 0;
void* operator new(size_t size) {
  if (size > SIZE_MAX - sizeof(Header)) throw std::bad_alloc();
  auto* h = static_cast<Header*>(std::malloc(sizeof(Header) + size));
  if (!h) throw std::bad_alloc();
  h->size = size; live += size; peak = std::max(peak, live); ++allocations;
  return h + 1;
}
void operator delete(void* p) noexcept {
  if (p) { auto* h = static_cast<Header*>(p) - 1; live -= h->size; std::free(h); }
}
void operator delete(void* p, size_t) noexcept { ::operator delete(p); }

int main() {
  struct Case { const char* name; std::string input; } cases[] = {
    {"short-ascii", "reading"},
    {"long-ascii", "characteristicallyinterconnected"},
    {"long-nfc", "caféanothercaféanothercafé"},
    {"combining", "long-decomposed-cafe\xcc\x81-example"},
  };
  constexpr int iterations = 500000;
  for (const auto& c : cases) {
    std::string word = c.input;
    size_t before = live, allocBefore = allocations; peak = live;
    auto result = utf8ComposeNfc(std::move(word));
    const auto extra = peak - before, count = allocations - allocBefore;
    volatile size_t checksum = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto cpuStart = std::clock();
    for (int i = 0; i < iterations; ++i) {
      std::string owned = c.input;
      auto normalized = utf8ComposeNfc(std::move(owned));
      checksum = checksum + normalized.size();
    }
    const auto cpuTicks = std::clock() - cpuStart;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count();
    std::printf("%s bytes=%zu extra_peak=%zu allocations=%zu wall_ns/op=%.2f cpu_ns/op=%.2f checksum=%zu\n",
                c.name, c.input.size(), extra, count, double(ns)/iterations,
                double(cpuTicks)*1e9/CLOCKS_PER_SEC/iterations, size_t(checksum));
  }
}
