#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

class CssParser;

// Incremental, conservative family discovery. This does not read fonts,
// modify saved layouts, or intern inline family choices. The caller must
// discard the result on any failure and may yield between 1 KiB chunks.
class PublisherFontPrepass {
 public:
  static constexpr size_t MAX_CHUNK = 1024;
  static constexpr size_t EXPAT_BUDGET = 64 * 1024;
  enum class Status : uint8_t { Skipped, Active, Complete, Unavailable };

  PublisherFontPrepass(CssParser& css, bool focusReadingEnabled);
  ~PublisherFontPrepass();
  PublisherFontPrepass(const PublisherFontPrepass&) = delete;
  PublisherFontPrepass& operator=(const PublisherFontPrepass&) = delete;

  Status status() const { return status_; }
  Status feed(const uint8_t* bytes, size_t count, bool final);
  // Valid only after Complete. Bit n represents family index n+1.
  uint64_t families() const;
  // Conservative chapter-wide cross-product of regular, bold and italic.
  // The actual renderer must reject a style absent from this mask.
  uint8_t styles() const;
  size_t expatPeakBytes() const;
  size_t expatLiveBytes() const;
  // Diagnostic: exact ancestor storage is released before font extraction.
  size_t ancestorRetainedBytes() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  Status status_ = Status::Unavailable;
};
