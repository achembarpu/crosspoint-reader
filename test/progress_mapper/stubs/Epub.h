#pragma once
#include <Print.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
class Epub {
 public:
  struct SpineItem {
    std::string href;
  };
  explicit Epub(std::vector<std::string> content) : content_(std::move(content)) {}
  int getSpineItemsCount() const { return static_cast<int>(content_.size()); }
  SpineItem getSpineItem(int spine) const {
    return spine >= 0 && spine < getSpineItemsCount() ? SpineItem{"chapter" + std::to_string(spine)} : SpineItem{};
  }
  size_t getBookSize() const {
    size_t size = 0;
    for (const auto& text : content_) size += text.size();
    return size;
  }
  size_t getCumulativeSpineItemSize(int spine) const {
    size_t size = 0;
    for (int i = 0; i <= spine && i < getSpineItemsCount(); ++i) size += content_[i].size();
    return size;
  }
  int getSpineIndexForSize(size_t position) const {
    for (int i = 0; i < getSpineItemsCount(); ++i)
      if (position <= getCumulativeSpineItemSize(i)) return i;
    return getSpineItemsCount() - 1;
  }
  float calculateProgress(int, float intra) const { return intra; }
  bool getItemSize(const std::string& href, size_t* size) const {
    for (int i = 0; i < getSpineItemsCount(); ++i)
      if (getSpineItem(i).href == href) {
        *size = content_[i].size();
        return true;
      }
    return false;
  }
  bool readItemContentsToStream(const std::string& href, Print& out, size_t chunk, bool = false) const {
    for (int i = 0; i < getSpineItemsCount(); ++i)
      if (getSpineItem(i).href == href) {
        for (size_t pos = 0; pos < content_[i].size();) {
          const size_t count = std::min(chunk, content_[i].size() - pos);
          out.write(reinterpret_cast<const uint8_t*>(content_[i].data() + pos), count);
          pos += count;
        }
        return true;
      }
    return false;
  }

 private:
  std::vector<std::string> content_;
};
