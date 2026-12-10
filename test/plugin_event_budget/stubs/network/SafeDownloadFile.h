#pragma once

#include <HalStorage.h>

class TaskWatchdogYield {
 public:
  void tick() {}
};

// The event-budget fixture controls transport and tracks temporary writes in memory.
// Production replacement and recovery are exercised in transfer_replace.
class SafeDownloadFile {
 public:
  ~SafeDownloadFile() {
    if (!temporary.empty()) Storage.remove(temporary.c_str());
  }
  bool begin(const std::string& path, bool requireAbsent) {
    if (requireAbsent && Storage.exists(path.c_str())) return false;
    destination = path;
    temporary = path + ".tmp";
    return Storage.openFileForWrite("TEST", temporary, output);
  }
  HalFile& file() { return output; }
  bool finish() {
    output.close();
    return Storage.replace(temporary.c_str(), destination.c_str());
  }

 private:
  HalFile output;
  std::string temporary;
  std::string destination;
};
