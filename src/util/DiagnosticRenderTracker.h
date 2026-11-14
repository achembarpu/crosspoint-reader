#pragma once

#include <atomic>
#include <cstdint>

// Notifications taken together are complete only after their render returns.
class DiagnosticRenderTracker {
 public:
  void posted() { outstanding.fetch_add(1, std::memory_order_acq_rel); }
  void completed(uint32_t count) {
    generation.fetch_add(1, std::memory_order_release);
    outstanding.fetch_sub(count, std::memory_order_acq_rel);
  }
  uint32_t completedRenders() const { return generation.load(std::memory_order_acquire); }
  bool busy() const { return outstanding.load(std::memory_order_acquire) != 0; }

 private:
  std::atomic<uint32_t> outstanding{0};
  std::atomic<uint32_t> generation{0};
};
