#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>
#include <memory>

// The caller owns both path strings and must reserve the paths until destruction.
class SpillIndex {
 public:
  struct Record {
    uint32_t hash;
    uint32_t offset;
  };

  // Compare equal-hash records by full name, then directory offset. Set order
  // negative, zero or positive; return false on I/O error. Context is borrowed.
  using Compare = bool (*)(void* context, const Record& a, const Record& b, int& order);

  SpillIndex(const char* firstPath, const char* secondPath, Compare compare, void* context);
  ~SpillIndex();
  SpillIndex(const SpillIndex&) = delete;
  SpillIndex& operator=(const SpillIndex&) = delete;

  bool append(Record record);
  bool finish();
  bool read(size_t index, Record& record, size_t probeNode = SIZE_MAX, bool* uniqueHash = nullptr) const;
  size_t size() const { return count; }
  // Delete only a file carrying this helper's marker; leave other files alone.
  static bool removeStale(const char* path);

 private:
  static constexpr size_t RUN_SLAB_RECORDS = 256;
  static constexpr size_t RUN_SLABS = 21;
  static constexpr size_t MAX_RECORDS = 65535;
  static constexpr size_t IO_RECORDS = 64;
  static constexpr size_t CACHE_SLAB_RECORDS = 128;
  static constexpr size_t CACHE_SLABS = 30;
  static constexpr unsigned CACHE_LEVELS = 12;
  static constexpr size_t HEADER_BYTES = 8;
  static constexpr uint32_t UNIQUE_HASH = 0x80000000u;
  struct CachedRecord {
    uint32_t index;
    Record record;
  };

  bool initialize();
  bool writeRun();
  bool compareRecords(const Record& a, const Record& b, int& order);
  bool siftDown(size_t root, size_t end);
  bool mergePass(size_t runSize);
  bool fillLookupCache();
  Record& runAt(size_t i) { return runSlabs[i / RUN_SLAB_RECORDS][i % RUN_SLAB_RECORDS]; }
  CachedRecord& cacheAt(size_t i) { return lookupCache[i / CACHE_SLAB_RECORDS][i % CACHE_SLAB_RECORDS]; }
  const CachedRecord& cacheAt(size_t i) const { return lookupCache[i / CACHE_SLAB_RECORDS][i % CACHE_SLAB_RECORDS]; }
  bool fail();

  const char* paths[2];
  Compare compare;
  void* context;
  bool owned[2] = {false, false};
  bool initialized = false;
  bool finished = false;
  bool failed = false;
  size_t count = 0;
  size_t buffered = 0;
  size_t runRecords = 0;
  unsigned active = 0;
  std::unique_ptr<Record[]> runSlabs[RUN_SLABS];
  std::unique_ptr<CachedRecord[]> lookupCache[CACHE_SLABS];
  size_t cacheCapacity = 0;
  mutable HalFile file;
};
