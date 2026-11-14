#pragma once

#include <common/FsName.h>
#include <common/FsStructs.h>
#include <common/upcase.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>

#include "CheckedDirectory.h"

namespace checked_destination {
inline bool validAbsolutePath(std::string_view path) {
  if (path.size() < 2 || path.front() != '/' || path.back() == '/' || path.find('\0') != std::string_view::npos)
    return false;
  size_t start = 1;
  while (start < path.size()) {
    const auto end = path.find('/', start);
    const size_t stop = end == std::string_view::npos ? path.size() : end;
    if (stop == start || path[start] == ' ' || path[stop - 1] == ' ' || path[stop - 1] == '.') return false;
    for (size_t i = start; i < stop; ++i) {
      const uint8_t c = static_cast<uint8_t>(path[i]);
      if (c < 0x80 && lfnReservedChar(c)) return false;
    }
    start = stop + 1;
  }
  return true;
}

// Compare UTF-16 units using the same uppercase table as pinned SdFat.
inline bool equivalent(const char* lhs, const char* rhs, bool& valid) {
#if !USE_UTF8_LONG_NAMES
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(lhs); *p; ++p)
    if (*p >= 0x80) {
      valid = false;
      return false;
    }
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(rhs); *p; ++p)
    if (*p >= 0x80) {
      valid = false;
      return false;
    }
#endif
  FsName a{}, b{};
  a.begin = lhs;
  a.end = lhs + std::strlen(lhs);
  a.reset();
  b.begin = rhs;
  b.end = rhs + std::strlen(rhs);
  b.reset();
  bool same = true;
  while (!a.atEnd() || !b.atEnd()) {
    const uint16_t ac = a.atEnd() ? 0 : a.get16();
    const uint16_t bc = b.atEnd() ? 0 : b.get16();
    if (ac == 0xffff || bc == 0xffff) {
      valid = false;
      return false;
    }
    if (toUpcase(ac) != toUpcase(bc)) same = false;
  }
  return same;
}

// SdFat only matches an 8.3 alias for names expressible without lost
// characters. Return whether the supplied name has such an 11-byte spelling.
inline bool shortName(const char* leaf, uint8_t out[11]) {
  std::memset(out, ' ', 11);
  if (!*leaf || *leaf == '.') return false;
  unsigned pos = 0;
  bool extension = false;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(leaf); *p; ++p) {
    if (*p == '.') {
      if (extension || !pos) return false;
      extension = true;
      pos = 8;
    } else {
      if (sfnReservedChar(*p) || pos >= (extension ? 11u : 8u)) return false;
      out[pos++] = (*p >= 'a' && *p <= 'z') ? *p - ('a' - 'A') : *p;
    }
  }
  return pos != 0 && (!extension || pos > 8);
}

template <typename File>
bool definitelyAbsent(File& dir, uint8_t type, const char* leaf, bool root, checked_directory::Service service = {}) {
  uint8_t alias[11];
  const bool hasAlias = shortName(leaf, alias);
  bool valid = true, collision = false, aliasCollision = false;
  // Validate UTF-8 even in an empty directory.
  (void)equivalent(leaf, leaf, valid);
  if (!valid) return false;
  // A FAT name can expand to 765 UTF-8 bytes; keep it off the small task stack.
  auto name = std::unique_ptr<char[]>(new (std::nothrow) char[768]);
  if (!name) return false;
  const bool complete = checked_directory::visit(
      dir, type, name.get(), 768,
      [&](const char* entry, bool) {
        if (equivalent(leaf, entry, valid)) collision = true;
        return valid;
      },
      hasAlias ? alias : nullptr, &aliasCollision, root, service);
  return complete && valid && !collision && !aliasCollision;
}

// The second leaf must not have an 8.3 spelling; this lets one raw FAT scan
// detect the first leaf's short alias while checking both long names.
template <typename File>
bool definitelyAbsentPair(File& dir, uint8_t type, const char* first, const char* second, char* name, size_t nameSize,
                          bool root, checked_directory::Service service = {}) {
  uint8_t firstAlias[11], secondAlias[11];
  const bool hasFirstAlias = shortName(first, firstAlias);
  if (shortName(second, secondAlias)) return false;
  bool valid = true, firstFound = false, secondFound = false, aliasFound = false;
  (void)equivalent(first, first, valid);
  if (!valid) return false;
  (void)equivalent(second, second, valid);
  if (!valid) return false;
  if (!name || nameSize < 768) return false;
  const bool complete = checked_directory::visit(
      dir, type, name, nameSize,
      [&](const char* entry, bool) {
        if (equivalent(first, entry, valid)) firstFound = true;
        if (valid && equivalent(second, entry, valid)) secondFound = true;
        return valid;
      },
      hasFirstAlias ? firstAlias : nullptr, &aliasFound, root, service);
  return complete && valid && !firstFound && !secondFound && !aliasFound;
}

// Cache and progress keys are hashes of the path spelling, while FAT lookup is
// case-insensitive and accepts short aliases. Require every existing component
// to match the spelling returned by directory enumeration.
template <typename Open>
bool exactPath(const std::string& path, uint8_t type, bool leafMayBeMissing, Open open,
               checked_directory::Service service = {}) {
  if (path.size() < 2 || path.front() != '/' || path.back() == '/' || path.find('\0') != std::string::npos)
    return false;
  auto name = std::unique_ptr<char[]>(new (std::nothrow) char[768]);
  if (!name) return false;
  std::string parent = "/";
  for (size_t start = 1; start < path.size();) {
    const size_t slash = path.find('/', start);
    const size_t stop = slash == std::string::npos ? path.size() : slash;
    if (stop == start || path[start] == ' ' || path[stop - 1] == ' ' || path[stop - 1] == '.') return false;
    for (size_t i = start; i < stop; ++i)
      if (static_cast<uint8_t>(path[i]) < 0x80 && lfnReservedChar(path[i])) return false;
    const std::string component = path.substr(start, stop - start);
    auto directory = open(parent.c_str());
    if (!directory || !directory.isDirectory()) return false;
    bool found = false, isDirectory = false;
    const bool scanned = checked_directory::visit(
        directory, type, name.get(), 768,
        [&](const char* entry, bool isDir) {
          if (component == entry) {
            if (found) return false;
            found = true;
            isDirectory = isDir;
          }
          return true;
        },
        nullptr, nullptr, parent == "/", service);
    const bool leaf = stop == path.size();
    bool ok = scanned && (found ? (leaf || isDirectory)
                                : (leaf && leafMayBeMissing &&
                                   definitelyAbsent(directory, type, component.c_str(), parent == "/", service)));
    if (!directory.close() || !ok) return false;
    if (leaf) return true;
    if (parent != "/") parent += '/';
    parent += component;
    start = stop + 1;
  }
  return false;
}
}  // namespace checked_destination
