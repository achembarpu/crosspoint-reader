#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
namespace bookkey {
constexpr size_t MAX_KEY_LEN = 32;
bool write(const std::string& path, const uint8_t* key, size_t size, int64_t expires);
size_t read(const std::string& path, uint8_t (&key)[MAX_KEY_LEN], int64_t* expires);
}  // namespace bookkey
