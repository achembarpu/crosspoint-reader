#include <PluginManifestReader.h>

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

static bool failArrayAllocation = false;
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  return failArrayAllocation ? nullptr : std::malloc(size);
}
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer, size_t) noexcept { std::free(pointer); }

struct FakeFile {
  std::string bytes;
  size_t pos = 0;
  size_t limit = std::numeric_limits<size_t>::max();
  bool directory = false;
  uint64_t overrideSize = 0;
  explicit operator bool() const { return true; }
  bool isDirectory() const { return directory; }
  uint64_t fileSize64() const { return overrideSize ? overrideSize : bytes.size(); }
  int read(void* out, size_t count) {
    const size_t available = std::min(bytes.size() - pos, limit - std::min(limit, pos));
    const size_t n = std::min(count, available);
    std::memcpy(out, bytes.data() + pos, n);
    pos += n;
    return static_cast<int>(n);
  }
};

static void compare(const std::string& input) {
  JsonDocument expected;
  const bool originalOk =
      !input.empty() && input.size() <= 64 * 1024 && deserializeJson(expected, input) == DeserializationError::Ok;
  FakeFile file{input};
  JsonDocument actual;
  const bool newOk = parsePluginManifest(file, actual);
  assert(originalOk == newOk);
  if (originalOk) {
    std::string oldJson, newJson;
    serializeJson(expected, oldJson);
    serializeJson(actual, newJson);
    assert(oldJson == newJson);
    assert(file.pos == input.size());
  }
}

int main() {
  for (const std::string& text :
       std::vector<std::string>{R"({"title":"Test","mount":"files"})",
                                R"({"title":"old","ignored":{"arr":[1,true,null,"a\\b"]},"title":"new","mount":false})",
                                R"({"title":"x","ignored":1e})", R"({"title":"x","ignored":"bad\uXXXX"})",
                                R"({"title":"broken)", "{} trailing data", "[]", "true", "", std::string("{}\0junk", 7),
                                "{\"title\":\"" + std::string(65000, 'a') + "\"}"}) {
    compare(text);
  }
  compare("{}" + std::string(65534, ' '));
  compare("{}" + std::string(65535, ' '));

  // Exercise both ArduinoJson readers with the same truncated and malformed input.
  uint32_t random = 0x6c37a1u;
  constexpr char alphabet[] = "{}[],:\\\"' tfnrueals0123456789.eE+-xyz";
  for (int i = 0; i < 10000; ++i) {
    random = random * 1664525u + 1013904223u;
    std::string input;
    const size_t length = random % 96;
    for (size_t j = 0; j < length; ++j) {
      random = random * 1664525u + 1013904223u;
      input += alphabet[random % (sizeof(alphabet) - 1)];
    }
    compare(input);
  }

  // A complete first object cannot mask an I/O error later in the file.
  FakeFile trailing{"{}" + std::string(200, ' ')};
  trailing.limit = 128;
  JsonDocument doc;
  assert(!parsePluginManifest(trailing, doc));
  FakeFile shortRead{R"({"title":"something"})"};
  shortRead.limit = 4;
  assert(!parsePluginManifest(shortRead, doc));
  FakeFile directory{"{}"};
  directory.directory = true;
  assert(!parsePluginManifest(directory, doc));
  FakeFile huge{"{}"};
  huge.overrideSize = (uint64_t{1} << 32) + 2;
  assert(!parsePluginManifest(huge, doc));

  FakeFile fallback{"{\"title\":\"" + std::string(4000, 'x') + "\"}"};
  failArrayAllocation = true;
  assert(parsePluginManifest(fallback, doc));
  failArrayAllocation = false;
  assert(fallback.pos == fallback.bytes.size());
}
