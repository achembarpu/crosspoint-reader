#pragma once
#include <string>
namespace FsHelpers {
inline bool hasGifExtension(const std::string& name) { return name.ends_with(".gif"); }
}  // namespace FsHelpers
