#pragma once

#include <cstddef>

// A partial or oversized USB line must never stall the reader or become a command.
class DiagnosticLineReader {
 public:
  static constexpr size_t CAPACITY = 96;

  void discardUntilNewline() {
    length = 0;
    overflow = true;
  }

  const char* push(char c) {
    if (c == '\n') {
      if (overflow) {
        overflow = false;
        length = 0;
        return nullptr;
      }
      if (length && buffer[length - 1] == '\r') --length;
      buffer[length] = '\0';
      length = 0;
      return buffer;
    }
    if (overflow) return nullptr;
    if (c == '\0') {
      overflow = true;
      return nullptr;
    }
    if (length == CAPACITY - 1) {
      overflow = true;
      return nullptr;
    }
    buffer[length++] = c;
    return nullptr;
  }

 private:
  char buffer[CAPACITY] = {};
  size_t length = 0;
  bool overflow = false;
};
