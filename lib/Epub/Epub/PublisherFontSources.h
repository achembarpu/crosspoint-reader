#pragma once

#include "PublisherFontPath.h"
#include "css/PublisherFontTable.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>
#include <utility>

// One owned path arena serves a checked multi-name archive probe. Indices are
// valid only while this plan is alive. Invalid CSS URLs are unsupported sources,
// never aliases for a different ZIP member.
class PublisherFontSources {
 public:
  static constexpr uint8_t INVALID_SOURCE = 0xff;
  enum class Result : uint8_t { Ok, Invalid, OutOfMemory };

  Result build(const PublisherFontTable& table) {
    if (!table.faceCount()) {
      storage_.reset();
      return Result::Ok;
    }
    auto next = std::unique_ptr<SourcePlanData>(new (std::nothrow) SourcePlanData);
    if (!next) return Result::OutOfMemory;
    next->faceCount = table.faceCount();
    next->faceSources.fill(INVALID_SOURCE);
    size_t capacity = 0;
    for (size_t i = 0; i < next->faceCount; ++i) capacity += table.path(*table.face(i)).size();
    if (capacity) {
      next->bytes.reset(new (std::nothrow) char[capacity]);
      if (!next->bytes) return Result::OutOfMemory;
    }
    char path[PublisherFontTable::MAX_PATH + 1];
    size_t used = 0;
    for (size_t i = 0; i < next->faceCount; ++i) {
      const auto& face = *table.face(i);
      size_t length = 0;
      if (publisherFontPath::resolve(table.base(face), table.source(face), path, sizeof(path), length) !=
          publisherFontPath::Result::Ok)
        continue;
      uint8_t source = 0;
      for (; source < next->sourceCount; ++source) {
        if (next->sources[source] == std::string_view(path, length)) break;
      }
      if (source == next->sourceCount) {
        // Normalization cannot expand the base and URL bytes; this guards the
        // assumption as well as preventing an overflow if the resolver changes.
        if (length > capacity - used) return Result::Invalid;
        memcpy(next->bytes.get() + used, path, length);
        next->sources[source] = std::string_view(next->bytes.get() + used, length);
        used += length;
        ++next->sourceCount;
      }
      next->faceSources[i] = source;
    }
    storage_ = std::move(next);
    return Result::Ok;
  }

  uint8_t count() const { return storage_ ? storage_->sourceCount : 0; }
  const std::string_view* paths() const { return storage_ ? storage_->sources.data() : nullptr; }
  uint8_t sourceForFace(size_t face) const {
    return storage_ && face < storage_->faceCount ? storage_->faceSources[face] : INVALID_SOURCE;
  }

 private:
  struct SourcePlanData {
    std::unique_ptr<char[]> bytes;
    std::array<std::string_view, PublisherFontTable::MAX_FACES> sources{};
    std::array<uint8_t, PublisherFontTable::MAX_FACES> faceSources{};
    uint8_t faceCount = 0;
    uint8_t sourceCount = 0;
  };
  std::unique_ptr<SourcePlanData> storage_;
};
