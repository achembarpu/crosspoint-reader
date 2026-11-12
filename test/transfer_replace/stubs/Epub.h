#pragma once

#include <HalStorage.h>

#include <string>

// The real EPUB parser is tested separately; this stub exercises when its
// result is acted on by the protected download transaction.
class Epub {
 public:
  struct SyncMetadata {};
  Epub(const std::string& path, const std::string&) : path_(path) {}
  bool loadSyncMetadata(SyncMetadata&) {
    const auto it = fake::files.find(path_);
    return it != fake::files.end() && it->second->bytes == std::string("PK\x03\x04valid epub", 14);
  }

 private:
  std::string path_;
};
