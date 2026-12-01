#pragma once

#include <algorithm>
#include <cstddef>

// State for one segmented request. A resumed request whose Range is ignored
// can restart only when the caller explicitly requests an unbounded response.
class PluginFetchRange {
 public:
  PluginFetchRange(size_t requestedOffset, size_t segmentLimit)
      : written(requestedOffset), requestedOffset_(requestedOffset), segmentLimit_(segmentLimit) {}

  size_t writeSize(size_t size, bool segmentAllowed) const {
    if (!segmentAllowed || segmentLimit_ == 0) return size;
    if (written < requestedOffset_ || written - requestedOffset_ >= segmentLimit_) return 0;
    return std::min(size, segmentLimit_ - (written - requestedOffset_));
  }
  bool reachedBoundary(bool segmentAllowed) const {
    return segmentAllowed && segmentLimit_ > 0 && written >= requestedOffset_ &&
           written - requestedOffset_ >= segmentLimit_;
  }
  // Without a strong validator an initial transfer retries a full GET, not a Range.
  bool allowsRestart(bool hasStrongValidator) const {
    return segmentLimit_ == 0 || (requestedOffset_ == 0 && !hasStrongValidator);
  }
  template <typename Stage>
  bool rewind(Stage& stage) {
    if (!stage.rewind()) return false;
    written = 0;
    return true;
  }

  size_t written;

 private:
  size_t requestedOffset_;
  size_t segmentLimit_;
};
