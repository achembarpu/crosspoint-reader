#include <HalStorage.h>
#include <InflateStream.h>
#include <Logging.h>
#include <ZipFile.h>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

struct alignas(std::max_align_t) Allocation { size_t size; };
static size_t live = 0, peak = 0, allocations = 0;
static void* zipBenchMalloc(size_t size) {
  auto* p = static_cast<Allocation*>(std::malloc(sizeof(Allocation) + size));
  if (!p) return nullptr;
  p->size = size;
  live += size;
  peak = std::max(peak, live);
  ++allocations;
  return p + 1;
}
static void zipBenchFree(void* value) {
  if (!value) return;
  auto* p = static_cast<Allocation*>(value) - 1;
  live -= p->size;
  std::free(p);
}
#define malloc zipBenchMalloc
#define free zipBenchFree
#include ZIPFILE_IMPL
#undef free
#undef malloc

static void le16(std::vector<uint8_t>& out, uint16_t x) {
  out.push_back(x & 255); out.push_back(x >> 8);
}
static void le32(std::vector<uint8_t>& out, uint32_t x) { le16(out, x); le16(out, x >> 16); }
static std::vector<uint8_t> archive(size_t commentLength) {
  std::vector<uint8_t> out;
  le32(out, 0x04034b50); le16(out, 20); le16(out, 0); le16(out, 0);
  le32(out, 0); le32(out, 0); le32(out, 2048); le32(out, 2048);
  le16(out, 1); le16(out, 0); out.push_back('a'); out.insert(out.end(), 2048, 'x');
  const uint32_t central = out.size();
  le32(out, 0x02014b50); le16(out, 20); le16(out, 20); le16(out, 0); le16(out, 0);
  le32(out, 0); le32(out, 0); le32(out, 2048); le32(out, 2048);
  le16(out, 1); le16(out, 0); le16(out, 0); le16(out, 0); le16(out, 0);
  le32(out, 0); le32(out, 0); out.push_back('a');
  le32(out, 0x06054b50); le16(out, 0); le16(out, 0); le16(out, 1); le16(out, 1);
  le32(out, 47); le32(out, central); le16(out, commentLength);
  out.insert(out.end(), commentLength, 'c');
  return out;
}
int main() {
  const std::string path = "/book.epub";
  for (size_t comment : {size_t(0), size_t(100)}) {
    Storage.setFile(path, archive(comment));
    HalFile::readOffsets.reserve(32);
    size_t size = 0;
    {
      ZipFile zip(path);
      allocations = peak = live = HalFile::readBytes = HalFile::readCalls = 0;
      if (!zip.getInflatedFileSize("a", &size) || size != 2048) return 1;
    }
    const size_t allocs = allocations, maxBytes = peak, bytes = HalFile::readBytes, calls = HalFile::readCalls;
    if (live != 0) return 2;
    constexpr int iterations = 100000;
    volatile size_t checksum = 0;
    auto wallStart = std::chrono::steady_clock::now();
    auto cpuStart = std::clock();
    for (int i = 0; i < iterations; ++i) {
      HalFile::readOffsets.clear();
      ZipFile zip(path);
      if (!zip.getInflatedFileSize("a", &size)) return 3;
      checksum = checksum + size;
    }
    auto cpu = std::clock() - cpuStart;
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - wallStart).count();
    std::printf("comment=%zu zip_mallocs=%zu zip_peak_bytes=%zu read_bytes=%zu read_calls=%zu cpu_ns/op=%.2f wall_ns/op=%.2f checksum=%zu\n",
                comment, allocs, maxBytes, bytes, calls, double(cpu)*1e9/CLOCKS_PER_SEC/iterations,
                double(ns)/iterations, size_t(checksum));
  }
}
