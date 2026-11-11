#include "StoragePathUtils.h"

#include <HalStorage.h>

bool isPathDefinitelyAbsent(const std::string& path) { return Storage.isPathDefinitelyAbsent(path); }
