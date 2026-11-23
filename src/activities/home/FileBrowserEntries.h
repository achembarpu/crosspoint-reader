#pragma once

#include <FsHelpers.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <iterator>
#include <limits>
#include <string_view>

// Owns one snapshot of the directory. Names never move; sorting moves only
// pointers. Small blocks avoid a contiguous std::string array per entry.
class FileBrowserEntries {
  static constexpr size_t BLOCK_BYTES = 512;
  struct Block {
    std::unique_ptr<Block> next;
    size_t used = 0;
    char data[BLOCK_BYTES];
  };
  std::unique_ptr<Block> blocks;
  static constexpr size_t POINTERS_PER_BLOCK = 32;
  std::unique_ptr<std::unique_ptr<const char*[]>[]> indexBlocks;
  size_t indexBlockCount = 0;
  size_t indexBlockCapacity = 0;
  size_t count = 0;

  const char*& entry(size_t index) const { return indexBlocks[index / POINTERS_PER_BLOCK][index % POINTERS_PER_BLOCK]; }
  struct Iterator {
    using iterator_category = std::random_access_iterator_tag;
    using value_type = const char*;
    using difference_type = std::ptrdiff_t;
    using pointer = const char**;
    using reference = const char*&;
    const FileBrowserEntries* owner;
    difference_type index;
    reference operator*() const { return owner->entry(index); }
    reference operator[](difference_type n) const { return owner->entry(index + n); }
    Iterator& operator++() { ++index; return *this; }
    Iterator operator++(int) { auto old = *this; ++*this; return old; }
    Iterator& operator--() { --index; return *this; }
    Iterator operator--(int) { auto old = *this; --*this; return old; }
    Iterator& operator+=(difference_type n) { index += n; return *this; }
    Iterator& operator-=(difference_type n) { index -= n; return *this; }
    Iterator operator+(difference_type n) const { return {owner, index + n}; }
    Iterator operator-(difference_type n) const { return {owner, index - n}; }
    difference_type operator-(Iterator other) const { return index - other.index; }
    bool operator==(Iterator other) const { return index == other.index; }
    bool operator!=(Iterator other) const { return index != other.index; }
    bool operator<(Iterator other) const { return index < other.index; }
    bool operator>(Iterator other) const { return index > other.index; }
    bool operator<=(Iterator other) const { return index <= other.index; }
    bool operator>=(Iterator other) const { return index >= other.index; }
  };

 public:
  ~FileBrowserEntries() { clear(); }
  void clear() {
    while (blocks) {
      auto next = std::move(blocks->next);
      blocks = std::move(next);
    }
    indexBlocks.reset();
    count = indexBlockCount = indexBlockCapacity = 0;
  }
  bool empty() const { return count == 0; }
  size_t size() const { return count; }
  std::string_view operator[](size_t index) const { return entry(index); }

  bool add(const char* name, bool directory) {
    const size_t length = strlen(name);
    const size_t bytes = length + (directory ? 1 : 0) + 1;
    if (bytes > BLOCK_BYTES) return false;
    if (count >= static_cast<size_t>(std::numeric_limits<std::ptrdiff_t>::max())) return false;
    if (count % POINTERS_PER_BLOCK == 0) {
      if (indexBlockCount == indexBlockCapacity) {
        const size_t newCapacity = indexBlockCapacity ? indexBlockCapacity * 2 : 4;
        if (newCapacity <= indexBlockCapacity ||
            newCapacity > SIZE_MAX / sizeof(std::unique_ptr<const char*[]>)) return false;
        auto grown = makeUniqueNoThrow<std::unique_ptr<const char*[]>[]>(newCapacity);
        if (!grown) return false;
        for (size_t i = 0; i < indexBlockCount; ++i) grown[i] = std::move(indexBlocks[i]);
        indexBlocks = std::move(grown);
        indexBlockCapacity = newCapacity;
      }
      auto block = makeUniqueNoThrow<const char*[]>(POINTERS_PER_BLOCK);
      if (!block) return false;
      indexBlocks[indexBlockCount++] = std::move(block);
    }
    if (!blocks || BLOCK_BYTES - blocks->used < bytes) {
      auto block = makeUniqueNoThrow<Block>();
      if (!block) return false;
      block->next = std::move(blocks);
      blocks = std::move(block);
    }
    char* out = blocks->data + blocks->used;
    memcpy(out, name, length);
    if (directory) out[length] = '/';
    out[bytes - 1] = '\0';
    blocks->used += bytes;
    entry(count++) = out;
    return true;
  }
  void sort() {
    std::sort(Iterator{this, 0}, Iterator{this, static_cast<std::ptrdiff_t>(count)}, [](const char* a, const char* b) {
      const bool ad = a[strlen(a) - 1] == '/';
      const bool bd = b[strlen(b) - 1] == '/';
      return ad != bd ? ad : FsHelpers::naturalLess(a, b);
    });
  }

  template <typename Directory>
  bool load(Directory& root, char* name, size_t nameSize, bool showHidden, bool pickFirmware) {
    clear();
    root.rewindDirectory();
    for (auto file = root.openNextFile(); file; file = root.openNextFile()) {
      file.getName(name, nameSize);
      if (!name[0] || (!showHidden && name[0] == '.') || strcmp(name, "System Volume Information") == 0) continue;
      const bool directory = file.isDirectory();
      std::string_view filename{name};
      if (!directory && !(pickFirmware ? FsHelpers::checkFileExtension(filename, ".bin")
                                       : FsHelpers::hasReflowableBookExtension(filename) ||
                                             FsHelpers::hasXtcExtension(filename) || FsHelpers::hasImageExtension(filename)))
        continue;
      if (!add(name, directory)) {
        clear();
        return false;
      }
    }
    if (count > 1) sort();
    return true;
  }
};
