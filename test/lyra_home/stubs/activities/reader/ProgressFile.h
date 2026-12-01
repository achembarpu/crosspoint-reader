#pragma once
#include <algorithm>
#include <string>

#include "FakeProgress.h"
namespace ProgressFile {
constexpr size_t EPUB_IMAGE_PROGRESS_SIZE = 27;
enum class ReadResult { Missing, Loaded, IoError };
template <size_t N>
ReadResult read(const std::string&, uint8_t (&data)[N], size_t& size) {
  if (!fake::progressAvailable || fake::bytes.size() > N) return ReadResult::IoError;
  size = fake::bytes.size();
  std::copy(fake::bytes.begin(), fake::bytes.end(), data);
  return ReadResult::Loaded;
}
}  // namespace ProgressFile
