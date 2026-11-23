#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>
#include "FileBrowserEntries.h"

struct alignas(std::max_align_t) Header { size_t size; bool tracked; };
static bool tracking = false;
static size_t live = 0, peak = 0, requests = 0;
void* operator new(std::size_t size) {
  auto p = static_cast<Header*>(std::malloc(sizeof(Header) + size));
  if (!p) throw std::bad_alloc();
  p->size = size; p->tracked = tracking;
  if (tracking) { live += size; peak = std::max(peak, live); ++requests; }
  return p + 1;
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { try { return ::operator new(size); } catch (...) { return nullptr; } }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { try { return ::operator new(size); } catch (...) { return nullptr; } }
void operator delete(void* ptr) noexcept {
  if (!ptr) return;
  auto p = static_cast<Header*>(ptr) - 1;
  if (p->tracked) live -= p->size;
  std::free(p);
}
void operator delete[](void* ptr) noexcept { ::operator delete(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { ::operator delete(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { ::operator delete(ptr); }
struct Entry { std::string name; bool directory = false; };
struct File {
  const Entry* entry;
  explicit operator bool() const { return entry != nullptr; }
  void getName(char* name, size_t n) { snprintf(name, n, "%s", entry->name.c_str()); }
  bool isDirectory() { return entry->directory; }
};
struct Directory {
  const std::vector<Entry>& entries;
  size_t next = 0;
  void rewindDirectory() { next = 0; }
  File openNextFile() { return {next < entries.size() ? &entries[next++] : nullptr}; }
};
struct Result { long us; size_t peakBytes, liveBytes, allocs, count; };
Result run(const std::vector<Entry>& input, bool packed) {
  Directory dir{input}; char name[500];
  live = peak = requests = 0; tracking = true;
  const auto begin = std::chrono::steady_clock::now();
  size_t count = 0, finalBytes = 0, peakBytes = 0, allocs = 0;
  {
    if (packed) {
      FileBrowserEntries files;
      if (!files.load(dir, name, sizeof name, false, false)) std::abort();
      count = files.size(); finalBytes = live; peakBytes = peak; allocs = requests;
    } else {
      std::vector<std::string> files;
      dir.rewindDirectory();
      size_t entryCount = 0;
      for (auto f = dir.openNextFile(); f; f = dir.openNextFile()) ++entryCount;
      dir.rewindDirectory(); files.reserve(entryCount);
      for (auto f = dir.openNextFile(); f; f = dir.openNextFile()) {
        f.getName(name, sizeof name);
        if (name[0] == '.' || strcmp(name, "System Volume Information") == 0) continue;
        if (f.isDirectory()) files.emplace_back(std::string(name) + "/");
        else { std::string_view n{name}; if (FsHelpers::hasReflowableBookExtension(n) || FsHelpers::hasXtcExtension(n) || FsHelpers::hasImageExtension(n)) files.emplace_back(n); }
      }
      FsHelpers::sortFileList(files);
      count = files.size(); finalBytes = live; peakBytes = peak; allocs = requests;
    }
  }
  const auto end = std::chrono::steady_clock::now(); tracking = false;
  if (live != 0) std::abort();
  return {std::chrono::duration_cast<std::chrono::microseconds>(end-begin).count(), peakBytes, finalBytes, allocs, count};
}
int main() {
  for (const int scenario : {0,1,2,3}) {
    std::vector<Entry> fixture;
    for (int i = 9999; i >= 0; --i) {
      char name[100];
      if (scenario == 0 && i >= 10) snprintf(name,sizeof name,"ignored%05d.zip",i);
      else if (scenario == 2) snprintf(name,sizeof name,"very-long-sample-book-title-%05d.epub",i);
      else if (scenario == 3) snprintf(name,sizeof name,"ignored%05d.zip",i);
      else snprintf(name,sizeof name,"book%05d.epub",i);
      fixture.push_back({name});
    }
    std::vector<long> oldTimes, newTimes; Result old{}, newer{};
    for (int i=0;i<31;i++) {
      if (i % 2) { newer=run(fixture,true); old=run(fixture,false); }
      else { old=run(fixture,false); newer=run(fixture,true); }
      oldTimes.push_back(old.us); newTimes.push_back(newer.us);
    }
    std::sort(oldTimes.begin(),oldTimes.end()); std::sort(newTimes.begin(),newTimes.end());
    printf("scenario=%s entries=10000 visible=%zu baseline: median=%ldus peak=%zu live=%zu allocs=%zu packed: median=%ldus peak=%zu live=%zu allocs=%zu\n", scenario==0?"sparse":scenario==1?"dense-short":scenario==2?"dense-long":"none", old.count,oldTimes[15],old.peakBytes,old.liveBytes,old.allocs,newTimes[15],newer.peakBytes,newer.liveBytes,newer.allocs);
  }
}
