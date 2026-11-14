#pragma once

#include <HalStorage.h>
#include <Print.h>

#include <string>

// Publishes a generated image only after every write and the file close succeed.
class CheckedImageFile final : public Print {
 public:
  CheckedImageFile(const char* module, const std::string& path)
      : module(module), path(path), temporary(path + ".tmp") {}
  ~CheckedImageFile() {
    if (opened) close();
    if (attempted && !published && !keepTemporary) Storage.remove(temporary.c_str());
  }

  bool open() {
    attempted = true;
    opened = Storage.openFileForWrite(module, temporary, file);
    return opened;
  }

  bool openPreservingTemporary() {
    if (!Storage.isPathDefinitelyAbsent(temporary)) return false;
    return open();
  }

  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* data, size_t count) override {
    if (!opened) {
      valid = false;
      return 0;
    }
    const size_t written = file.write(data, count);
    valid = valid && written == count;
    return written;
  }
  bool writeAll(const uint8_t* data, size_t count) { return write(data, count) == count; }
  const std::string& outputPath() const { return path; }
  bool close() {
    if (!opened) return false;
    opened = false;
    closed = file.close();
    return closed;
  }
  bool hasRetainedTemporary() const { return keepTemporary; }
  bool publish() { return publishFile(false, false); }
  bool publishReplacing() { return publishFile(true, false); }
  bool publishReplacingKeepingTemporary() { return publishFile(true, true); }

 private:
  bool publishFile(bool replace, bool keepOnFailure) {
    if (opened) close();
    if (!closed || !valid) return false;
    published = replace ? Storage.replaceFile(temporary.c_str(), path.c_str())
                        : Storage.rename(temporary.c_str(), path.c_str());
    keepTemporary = !published && keepOnFailure;
    return published;
  }

  const char* module;
  const std::string path;
  const std::string temporary;
  HalFile file;
  bool attempted = false;
  bool opened = false;
  bool closed = false;
  bool valid = true;
  bool published = false;
  bool keepTemporary = false;
};
