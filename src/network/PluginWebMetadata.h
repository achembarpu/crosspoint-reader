#pragma once

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

namespace PluginWebMetadata {

// ArduinoJson allocates pools and strings through this allocator. Each document
// owns its allocator and stays within the requested live-byte limit.
class BudgetAllocator final : public ArduinoJson::Allocator {
 public:
  explicit BudgetAllocator(size_t limit) : limit_(limit) {}
  void* allocate(size_t size) override {
    if (size > limit_ - used_ || size > std::numeric_limits<size_t>::max() - sizeof(Header)) return nullptr;
    auto* block = static_cast<Header*>(std::malloc(sizeof(Header) + size));
    if (!block) return nullptr;
    block->size = size;
    used_ += size;
    return block + 1;
  }
  void deallocate(void* ptr) override {
    if (!ptr) return;
    auto* block = static_cast<Header*>(ptr) - 1;
    used_ -= block->size;
    std::free(block);
  }
  void* reallocate(void* ptr, size_t size) override {
    if (!ptr) return allocate(size);
    if (!size) {
      deallocate(ptr);
      return nullptr;
    }
    auto* block = static_cast<Header*>(ptr) - 1;
    const size_t old = block->size;
    if (size > limit_ - (used_ - old) || size > std::numeric_limits<size_t>::max() - sizeof(Header)) return nullptr;
    auto* resized = static_cast<Header*>(std::realloc(block, sizeof(Header) + size));
    if (!resized) return nullptr;
    resized->size = size;
    used_ = used_ - old + size;
    return resized + 1;
  }

 private:
  struct alignas(std::max_align_t) Header {
    size_t size;
  };
  size_t limit_;
  size_t used_ = 0;
};

// Reads the whole bounded input, including bytes after the JSON value, so a
// short SD read never publishes partial metadata.
template <typename File>
class Reader {
 public:
  Reader(File& file, size_t size) : file_(file), remaining_(size) {}
  int read() {
    if (pos_ == size_) {
      if (failed_ || !remaining_) return -1;
      const size_t wanted = std::min(remaining_, sizeof(buffer_));
      if (file_.read(buffer_, wanted) != static_cast<int>(wanted)) {
        failed_ = true;
        return -1;
      }
      remaining_ -= wanted;
      size_ = wanted;
      pos_ = 0;
    }
    return static_cast<unsigned char>(buffer_[pos_++]);
  }
  size_t readBytes(char* out, size_t count) {
    size_t i = 0;
    while (i < count) {
      const int c = read();
      if (c < 0) break;
      out[i++] = static_cast<char>(c);
    }
    return i;
  }
  bool finish() {
    while (read() >= 0) {
    }
    return !failed_;
  }

 private:
  File& file_;
  size_t remaining_;
  char buffer_[128];
  size_t pos_ = 0;
  size_t size_ = 0;
  bool failed_ = false;
};

// Files may contain much more plugin configuration than the four fields used
// by the browser. Large fields, invalid JSON and read errors leave defaults.
template <typename File>
bool apply(File& file, size_t maxBytes, JsonObject out) {
  if (!file || file.isDirectory()) return false;
  const auto size = file.fileSize64();
  if (!size || size > maxBytes) return false;
  struct State {
    State(File& input, size_t inputSize) : metadata(&budget), reader(input, inputSize) {}
    JsonDocument filter;
    BudgetAllocator budget{8192};
    JsonDocument metadata;
    Reader<File> reader;
  };
  const auto state = makeUniqueNoThrow<State>(file, static_cast<size_t>(size));
  if (!state) {
    LOG_ERR("WEB", "OOM: %u-byte plugin metadata state", static_cast<unsigned>(sizeof(State)));
    return false;
  }
  for (const char* field : {"title", "version", "author", "mount"}) state->filter[field] = true;
  if (deserializeJson(state->metadata, state->reader, DeserializationOption::Filter(state->filter)) !=
          DeserializationError::Ok ||
      state->metadata.overflowed() || !state->reader.finish())
    return false;
  for (const char* field : {"title", "version", "author", "mount"}) {
    const char* value = state->metadata[field].template as<const char*>();
    if (value && std::strlen(value) <= 96) out[field] = std::string(value);
  }
  return true;
}
}  // namespace PluginWebMetadata
