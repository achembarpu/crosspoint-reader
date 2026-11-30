#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace fake { inline std::vector<uint8_t> hashed; }
class MD5Builder {
 public:
  void begin() { fake::hashed.clear(); }
  void add(const uint8_t* bytes, size_t count) { fake::hashed.insert(fake::hashed.end(), bytes, bytes + count); }
  void add(const char*) {}
  void calculate() {}
  std::string toString() { return "hash"; }
};
