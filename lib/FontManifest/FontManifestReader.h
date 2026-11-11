#pragma once

#include <ArduinoJson.h>
#include <Memory.h>
#include <StreamingJsonParser.h>

#include <cstddef>
#include <cstring>

enum class FontManifestReadResult { Ok, Invalid, OutOfMemory, IoError, VisitorFailed };

template <typename File>
class FontManifestBufferedReader {
 public:
  explicit FontManifestBufferedReader(File& file) : file_(file) {}
  int read() {
    if (pos_ == size_) {
      const int count = file_.read(buffer_, sizeof(buffer_));
      if (count < 0) failed_ = true;
      if (count <= 0) return -1;
      size_ = static_cast<size_t>(count);
      pos_ = 0;
    }
    return static_cast<unsigned char>(buffer_[pos_++]);
  }
  bool failed() const { return failed_; }
  size_t readBytes(char* out, size_t count) {
    size_t readCount = 0;
    while (readCount < count) {
      const int c = read();
      if (c < 0) break;
      out[readCount++] = static_cast<char>(c);
    }
    return readCount;
  }

 private:
  File& file_;
  char buffer_[128];
  size_t pos_ = 0;
  size_t size_ = 0;
  bool failed_ = false;
};

// Walk a validated manifest with only one family DOM in memory at a time.
// The file must remain unchanged for the duration of all passes.
template <typename File, typename Visitor>
FontManifestReadResult visitFontManifestFamilies(File& file, JsonDocument& family, const JsonDocument& filter,
                                                 Visitor&& visitor) {
  struct Context {
    File& file;
    Visitor& visitor;
    JsonDocument& family;
    const JsonDocument& filter;
    size_t offset = 0;
    size_t familyStart = 0;
    unsigned depth = 0;
    bool familyKey = false;
    bool inFamilies = false;
    bool foundFamilies = false;
    bool expectFamilyElement = false;
    bool inString = false;
    bool escaped = false;
    FontManifestReadResult result = FontManifestReadResult::Ok;

    void acceptFamily() {
      const size_t resume = file.position();
      if (!file.seek(familyStart)) {
        result = FontManifestReadResult::IoError;
        return;
      }
      FontManifestBufferedReader<File> reader(file);
      const auto error = deserializeJson(family, reader, DeserializationOption::Filter(filter));
      if (reader.failed())
        result = FontManifestReadResult::IoError;
      else if (error)
        result = error == DeserializationError::NoMemory ? FontManifestReadResult::OutOfMemory
                                                         : FontManifestReadResult::Invalid;
      else if (!family.is<JsonObject>())
        result = FontManifestReadResult::Invalid;
      else if (!visitor(family.as<JsonObject>()))
        result = FontManifestReadResult::VisitorFailed;
      family.clear();
      if (!file.seek(resume)) result = FontManifestReadResult::IoError;
    }
  } context{file, visitor, family, filter};

  JsonCallbacks callbacks{};
  callbacks.ctx = &context;
  callbacks.onKey = [](void* ctx, const char* key, size_t len) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.depth == 1) c.familyKey = len == 8 && std::memcmp(key, "families", 8) == 0;
  };
  callbacks.onObjectStart = [](void* ctx) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.inFamilies && c.depth == 2) c.familyStart = c.offset;
    ++c.depth;
  };
  callbacks.onObjectEnd = [](void* ctx) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.inFamilies && c.depth == 3) c.acceptFamily();
    if (c.depth == 0)
      c.result = FontManifestReadResult::Invalid;
    else
      --c.depth;
  };
  callbacks.onArrayStart = [](void* ctx) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.depth == 1 && c.familyKey) {
      if (c.foundFamilies) c.result = FontManifestReadResult::Invalid;
      c.foundFamilies = true;
      c.inFamilies = true;
      c.expectFamilyElement = true;
    } else if (c.inFamilies && c.depth == 2) {
      c.result = FontManifestReadResult::Invalid;
    }
    ++c.depth;
  };
  callbacks.onArrayEnd = [](void* ctx) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.inFamilies && c.depth == 2) c.inFamilies = false;
    if (c.depth == 0)
      c.result = FontManifestReadResult::Invalid;
    else
      --c.depth;
  };
  callbacks.onString = [](void* ctx, const char*, size_t) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.inFamilies && c.depth == 2) c.result = FontManifestReadResult::Invalid;
  };
  callbacks.onNumber = [](void* ctx, const char*, size_t) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.inFamilies && c.depth == 2) c.result = FontManifestReadResult::Invalid;
  };
  callbacks.onBool = [](void* ctx, bool) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.inFamilies && c.depth == 2) c.result = FontManifestReadResult::Invalid;
  };
  callbacks.onNull = [](void* ctx) {
    auto& c = *static_cast<Context*>(ctx);
    if (c.inFamilies && c.depth == 2) c.result = FontManifestReadResult::Invalid;
  };

  auto parser = makeUniqueNoThrow<StreamingJsonParser>(callbacks);
  if (!parser) return FontManifestReadResult::OutOfMemory;
  if (!file.seek(0)) return FontManifestReadResult::IoError;
  char buffer[128];
  for (;;) {
    const int read = file.read(buffer, sizeof(buffer));
    if (read < 0) return FontManifestReadResult::IoError;
    if (read == 0) break;
    for (int i = 0; i < read && context.result == FontManifestReadResult::Ok; ++i) {
      const char ch = buffer[i];
      if (context.inString) {
        if (context.escaped)
          context.escaped = false;
        else if (ch == '\\')
          context.escaped = true;
        else if (ch == '"')
          context.inString = false;
      } else {
        if (context.inFamilies && context.depth == 2) {
          if (ch == ',')
            context.expectFamilyElement = true;
          else if (context.expectFamilyElement && ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            if (ch != '{' && ch != ']') return FontManifestReadResult::Invalid;
            context.expectFamilyElement = false;
          }
        }
        if (ch == '"') {
          context.inString = true;
          // Oversized keys have no SAX callback; clear the previous key before
          // the parser starts every new root-level string.
          if (context.depth == 1) context.familyKey = false;
        }
      }
      parser->feed(buffer + i, 1);
      if (parser->hasError()) return FontManifestReadResult::Invalid;
      ++context.offset;
    }
    if (context.result != FontManifestReadResult::Ok) return context.result;
  }
  return context.foundFamilies && !context.inFamilies && context.depth == 0 ? FontManifestReadResult::Ok
                                                                            : FontManifestReadResult::Invalid;
}
