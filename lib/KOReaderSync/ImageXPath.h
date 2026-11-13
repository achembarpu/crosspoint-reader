#pragma once

#include <string_view>

namespace image_xpath {
// Recognize both element-only and KOReader offset forms, even if the full
// ancestry cannot be resolved. An image must never become a text offset.
inline bool isImage(std::string_view xpath) {
  const auto text = xpath.rfind("/text()");
  if (text != std::string_view::npos) {
    xpath = xpath.substr(0, text);
  } else {
    const auto dot = xpath.rfind('.');
    if (dot != std::string_view::npos && dot + 1 < xpath.size()) {
      bool digits = true;
      for (size_t i = dot + 1; i < xpath.size(); ++i) digits = digits && xpath[i] >= '0' && xpath[i] <= '9';
      if (digits) xpath = xpath.substr(0, dot);
    }
  }
  const auto slash = xpath.rfind('/');
  if (slash == std::string_view::npos) return false;
  auto name = xpath.substr(slash + 1);
  const auto bracket = name.find('[');
  if (bracket != std::string_view::npos) name = name.substr(0, bracket);
  const auto equals = [name](std::string_view expected) {
    if (name.size() != expected.size()) return false;
    for (size_t i = 0; i < name.size(); ++i) {
      char c = name[i];
      if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
      if (c != expected[i]) return false;
    }
    return true;
  };
  return equals("img") || equals("image");
}
}  // namespace image_xpath
