#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdio>

class DiagnosticReplyBuffer {
 public:
  static constexpr size_t CAPACITY = 256;

  bool format(const char* format, ...) {
    if (pending()) return false;
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (written < 0 || static_cast<size_t>(written) >= sizeof(buffer)) return false;
    length = static_cast<size_t>(written);
    offset = 0;
    return true;
  }
  bool pending() const { return offset < length; }
  const char* data() const { return buffer + offset; }
  size_t remaining() const { return length - offset; }
  size_t sent() const { return offset; }
  void advance(size_t count) { offset += count <= remaining() ? count : remaining(); }
  void clear() { offset = length = 0; }

 private:
  char buffer[CAPACITY] = {};
  size_t length = 0;
  size_t offset = 0;
};
