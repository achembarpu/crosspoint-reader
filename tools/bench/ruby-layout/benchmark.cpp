#include <Epub/ParsedText.h>
#include <GfxRenderer.h>
#include <time.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {
struct alignas(std::max_align_t) Header {
  size_t size;
};
size_t liveBytes = 0;
size_t peakBytes = 0;
size_t allocations = 0;
size_t allocatedBytes = 0;
bool measuring = false;

void* allocate(size_t size) {
  auto* header = static_cast<Header*>(std::malloc(sizeof(Header) + size));
  if (!header) throw std::bad_alloc();
  header->size = size;
  liveBytes += size;
  if (measuring) {
    ++allocations;
    allocatedBytes += size;
    peakBytes = std::max(peakBytes, liveBytes);
  }
  return header + 1;
}
void release(void* ptr) noexcept {
  if (!ptr) return;
  auto* header = static_cast<Header*>(ptr) - 1;
  liveBytes -= header->size;
  std::free(header);
}
uint64_t threadCpuNanos() {
  timespec ts{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) std::abort();
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + ts.tv_nsec;
}
}  // namespace
void* operator new(size_t size) { return allocate(size); }
void* operator new[](size_t size) { return allocate(size); }
void* operator new(size_t size, const std::nothrow_t&) noexcept {
  try {
    return allocate(size);
  } catch (...) {
    return nullptr;
  }
}
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  try {
    return allocate(size);
  } catch (...) {
    return nullptr;
  }
}
void operator delete(void* ptr) noexcept { release(ptr); }
void operator delete[](void* ptr) noexcept { release(ptr); }
void operator delete(void* ptr, size_t) noexcept { release(ptr); }
void operator delete[](void* ptr, size_t) noexcept { release(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { release(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { release(ptr); }

int main(int argc, char** argv) {
  const char* scenario = argc > 1 ? argv[1] : "plain";
  const bool mixed = std::strstr(scenario, "mixed") != nullptr;
  const bool dense = std::strcmp(scenario, "dense") == 0;
  const bool cjk = std::strncmp(scenario, "cjk", 3) == 0;
  const bool shortParagraph = std::strncmp(scenario, "short", 5) == 0;
  const unsigned iterations = argc > 2 ? static_cast<unsigned>(std::strtoul(argv[2], nullptr, 10)) : 4000;
  if (iterations == 0) return 2;
  GfxRenderer renderer;
  uint64_t checksum = 0, elapsed = 0, totalAllocations = 0, totalAllocatedBytes = 0, totalPeak = 0;
  for (unsigned round = 0; round < iterations; ++round) {
    ParsedText paragraph(false, false, BlockStyle{}, 0);
    constexpr const char* words[] = {"The",  "reading", "experience", "benefits", "from",
                                     "fast", "layout",  "on",         "small",    "devices"};
    const unsigned wordCount = shortParagraph ? 20 : 100;
    for (unsigned i = 0; i < wordCount; ++i) {
      paragraph.addWord(cjk ? "漢" : words[i % 10], EpdFontFamily::REGULAR, false, false, i * 12, 0, 0, cjk);
    }
    if (mixed) {
      paragraph.setRubyForWordAt(shortParagraph ? 6 : 22, "ruby");
      paragraph.setRubyForWordAt(shortParagraph ? 13 : 73, "reading");
    }
    if (dense)
      for (unsigned i = 0; i < 100; i += 5) paragraph.setRubyForWordAt(i, "reading");
    size_t lines = 0;
    const auto before = liveBytes;
    peakBytes = before;
    allocations = 0;
    allocatedBytes = 0;
    measuring = true;
    const auto start = threadCpuNanos();
    paragraph.layoutAndExtractLines(renderer, 0, 350, [&](std::unique_ptr<TextBlock> line, uint32_t offset) {
      ++lines;
      checksum += line->wordCount() + offset + line->getRubyTexts().size();
    });
    const auto stop = threadCpuNanos();
    measuring = false;
    elapsed += stop - start;
    totalAllocations += allocations;
    totalAllocatedBytes += allocatedBytes;
    totalPeak += peakBytes - before;
    checksum += lines;
  }
  std::printf(
      "%s,iterations=%u,cpu_ns_per_paragraph=%.1f,allocations_per_paragraph=%.1f,requested_bytes_per_paragraph=%.1f,"
      "peak_extra_requested_bytes=%.1f,checksum=%llu\n",
      scenario, iterations, double(elapsed) / iterations, double(totalAllocations) / iterations,
      double(totalAllocatedBytes) / iterations, double(totalPeak) / iterations,
      static_cast<unsigned long long>(checksum));
}
