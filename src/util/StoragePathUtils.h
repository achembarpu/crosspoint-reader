#pragma once
#include <string>

// Returns false on collision, path ambiguity, or any storage error. The caller
// must keep the target directory exclusively owned until creation completes.
bool isPathDefinitelyAbsent(const std::string& path);
