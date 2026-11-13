#pragma once

#include <string>

namespace section_path {
// A leaf is also absent when a checked ancestor is absent. An unreadable
// parent is not proof of absence.
template <typename Probe>
bool definitelyAbsent(std::string path, Probe probe) {
  while (path.size() > 1) {
    if (probe(path)) return true;
    const size_t slash = path.rfind('/');
    if (slash == std::string::npos || slash == 0) break;
    path.resize(slash);
  }
  return false;
}
}  // namespace section_path
