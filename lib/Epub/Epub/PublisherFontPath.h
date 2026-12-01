#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

// The base is already a literal ZIP directory. Only the CSS URL is decoded.
// Never use this output as an SD filesystem path.
namespace publisherFontPath {
enum class Result : uint8_t { Ok, Invalid, TooLong };

inline int hex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

inline Result resolve(std::string_view base, std::string_view source, char* output, size_t capacity, size_t& length) {
  length = 0;
  if (!output || capacity < 2 || source.empty() || source.front() == '/' ||
      (!base.empty() && (base.front() == '/' || base.back() != '/')))
    return Result::Invalid;
  size_t start = 0;
  bool lastWasSeparator = false;
  const auto finish = [&](bool separator) -> Result {
    const size_t componentLength = length - start;
    if (!componentLength) return Result::Invalid;
    if (componentLength == 1 && output[start] == '.') {
      length = start;
    } else if (componentLength == 2 && output[start] == '.' && output[start + 1] == '.') {
      length = start;
      if (!length) return Result::Invalid;
      --length;
      while (length && output[length - 1] != '/') --length;
    } else if (separator) {
      if (length + 1 >= capacity) return Result::TooLong;
      output[length++] = '/';
    }
    start = length;
    return Result::Ok;
  };
  const auto consume = [&](unsigned char c, bool rawUrl) -> Result {
    if (c < 0x20 || c == 0x7f || c == '\\' || (rawUrl && (c == ':' || c == '?' || c == '#'))) return Result::Invalid;
    if (c == '/') {
      const auto result = finish(true);
      if (result != Result::Ok) return result;
      lastWasSeparator = true;
      return Result::Ok;
    }
    if (length + 1 >= capacity) return Result::TooLong;
    output[length++] = static_cast<char>(c);
    lastWasSeparator = false;
    return Result::Ok;
  };
  for (const char c : base) {
    const auto result = consume(static_cast<unsigned char>(c), false);
    if (result != Result::Ok) return result;
  }
  for (size_t i = 0; i < source.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(source[i]);
    const bool encoded = c == '%';
    if (encoded) {
      if (i + 2 >= source.size()) return Result::Invalid;
      const int high = hex(source[i + 1]), low = hex(source[i + 2]);
      if (high < 0 || low < 0) return Result::Invalid;
      c = static_cast<unsigned char>((high << 4) | low);
      i += 2;
      if (c == '/' || c == '\\') return Result::Invalid;
    }
    const auto result = consume(c, !encoded);
    if (result != Result::Ok) return result;
  }
  if (lastWasSeparator) return Result::Invalid;
  const auto result = finish(false);
  if (result != Result::Ok || !length || output[length - 1] == '/') return Result::Invalid;
  output[length] = '\0';
  return Result::Ok;
}
}  // namespace publisherFontPath
