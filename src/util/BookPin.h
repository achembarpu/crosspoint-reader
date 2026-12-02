#pragma once

#include <string>

// A user's library pin lives with the other book state, so moves carry it and
// clearing generated reading data preserves it.
bool isBookPinned(const std::string& path);
bool setBookPinned(const std::string& path, bool pinned);
