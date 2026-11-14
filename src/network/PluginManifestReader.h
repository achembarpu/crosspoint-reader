#pragma once

#include <ArduinoJson.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstddef>

// Read and validate the complete bounded file, while letting ArduinoJson keep
// its existing unfiltered parsing and error behavior.
template <typename File, size_t BufferSize>
class PluginManifestReader {
 public:
  PluginManifestReader(File& file, size_t size, char* buffer) : file_(file), remaining_(size), data_(buffer) {}

  int read() {
    if (pos_ == size_) {
      if (failed_ || remaining_ == 0) return -1;
      const size_t wanted = std::min(remaining_, BufferSize);
      const auto read = file_.read(data_, wanted);
      if (read != static_cast<int>(wanted)) {
        failed_ = true;
        return -1;
      }
      remaining_ -= wanted;
      size_ = wanted;
      pos_ = 0;
    }
    return static_cast<unsigned char>(data_[pos_++]);
  }

  size_t readBytes(char* out, size_t count) {
    size_t readCount = 0;
    while (readCount < count) {
      const int value = read();
      if (value < 0) break;
      out[readCount++] = static_cast<char>(value);
    }
    return readCount;
  }

  bool finish() {
    while (!failed_ && remaining_ > 0) {
      const size_t wanted = std::min(remaining_, BufferSize);
      const auto read = file_.read(data_, wanted);
      if (read != static_cast<int>(wanted)) {
        failed_ = true;
      } else {
        remaining_ -= wanted;
      }
    }
    return !failed_;
  }

 private:
  File& file_;
  size_t remaining_;
  char* data_;
  size_t pos_ = 0;
  size_t size_ = 0;
  bool failed_ = false;
};

template <size_t BufferSize, typename File>
bool parsePluginManifestWithBuffer(File& file, size_t size, char* buffer, JsonDocument& out) {
  PluginManifestReader<File, BufferSize> reader(file, size, buffer);
  if (deserializeJson(out, reader) != DeserializationError::Ok) return false;
  return reader.finish();
}

template <typename File>
bool parsePluginManifest(File& file, JsonDocument& out) {
  if (!file || file.isDirectory()) return false;
  const auto fileSize = file.fileSize64();
  if (fileSize == 0 || fileSize > 64 * 1024) return false;
  const size_t size = static_cast<size_t>(fileSize);
  if (size > 128) {
    constexpr unsigned BUFFER_SIZE = 1024;
    const auto buffer = makeUniqueNoThrow<char[]>(BUFFER_SIZE);
    if (buffer) return parsePluginManifestWithBuffer<BUFFER_SIZE>(file, size, buffer.get(), out);
    LOG_ERR("WEB", "OOM: %u bytes for plugin manifest buffer", BUFFER_SIZE);
  }
  char buffer[128];
  return parsePluginManifestWithBuffer<sizeof(buffer)>(file, size, buffer, out);
}
