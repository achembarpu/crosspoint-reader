#pragma once

#include <array>
#include <cstddef>
#include <type_traits>

namespace sectionCache {

// Preserve the existing POD table format while reducing SD calls.
template <typename T, typename File, typename Entries, typename Select>
bool writeTable(File& file, const Entries& entries, Select select) {
  static_assert(std::is_trivially_copyable_v<T>);
  std::array<T, 32> buffer{};
  size_t count = 0;
  for (size_t i = 0; i < entries.size(); ++i) {
    buffer[count++] = select(entries[i]);
    if (count == buffer.size()) {
      const size_t bytes = count * sizeof(T);
      if (file.write(buffer.data(), bytes) != bytes) return false;
      count = 0;
    }
  }
  const size_t bytes = count * sizeof(T);
  return bytes == 0 || file.write(buffer.data(), bytes) == bytes;
}

}  // namespace sectionCache
