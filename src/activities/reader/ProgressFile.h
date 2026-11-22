#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace ProgressFile {

enum class Format : uint8_t { Reflowable, Xtc };
enum class ReadResult { Missing, Loaded, Unavailable };

struct Position {
  uint8_t bytes[10]{};
  size_t size = 0;
};

ReadResult read(const std::string& cachePath, Format format, Position& position);
bool save(const std::string& cachePath, Format format, const uint8_t* data, size_t size);

}  // namespace ProgressFile
