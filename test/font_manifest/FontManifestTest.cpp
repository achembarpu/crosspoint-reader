#include <FontManifestList.h>
#include <FontManifestReader.h>

#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static bool failNextArrayAllocation = false;
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  if (failNextArrayAllocation) {
    failNextArrayAllocation = false;
    return nullptr;
  }
  return std::malloc(size);
}
void operator delete[](void* ptr) noexcept { std::free(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { std::free(ptr); }

class File {
 public:
  explicit File(std::string text) : text_(std::move(text)) {}
  bool seek(size_t pos) {
    if (pos > text_.size() || failSeek_ || seekCalls_++ >= failSeekAfter_) return false;
    pos_ = pos;
    return true;
  }
  size_t position() const { return pos_; }
  int read() { return pos_ < text_.size() ? static_cast<unsigned char>(text_[pos_++]) : -1; }
  int read(void* dst, size_t count) {
    if (failRead_ || readCalls_++ >= failReadAfter_) return -1;
    count = std::min(count, std::min(maxRead_, text_.size() - pos_));
    std::memcpy(dst, text_.data() + pos_, count);
    pos_ += count;
    return static_cast<int>(count);
  }
  size_t readBytes(char* dst, size_t count) { return static_cast<size_t>(read(dst, count)); }
  bool failSeek_ = false;
  bool failRead_ = false;
  size_t maxRead_ = static_cast<size_t>(-1);
  size_t failReadAfter_ = static_cast<size_t>(-1);
  size_t failSeekAfter_ = static_cast<size_t>(-1);

 private:
  size_t readCalls_ = 0;
  size_t seekCalls_ = 0;
  std::string text_;
  size_t pos_ = 0;
};

static void filterFamily(JsonDocument& filter) {
  filter["name"] = true;
  filter["description"] = true;
  filter["scripts"] = true;
  filter["files"][0]["name"] = true;
  filter["files"][0]["size"] = true;
  filter["files"][0]["crc32"] = true;
}

class CountingAllocator : public ArduinoJson::Allocator {
 public:
  struct alignas(std::max_align_t) Header {
    size_t size;
  };
  size_t live = 0;
  size_t peak = 0;
  bool fail = false;
  void* allocate(size_t size) override {
    if (fail) return nullptr;
    auto* h = static_cast<Header*>(std::malloc(sizeof(Header) + size));
    if (!h) return nullptr;
    h->size = size;
    live += size;
    peak = std::max(peak, live);
    return h + 1;
  }
  void deallocate(void* ptr) override {
    if (!ptr) return;
    auto* h = static_cast<Header*>(ptr) - 1;
    live -= h->size;
    std::free(h);
  }
  void* reallocate(void* ptr, size_t size) override {
    if (fail) return nullptr;
    if (!ptr) return allocate(size);
    auto* h = static_cast<Header*>(ptr) - 1;
    const size_t old = h->size;
    h = static_cast<Header*>(std::realloc(h, sizeof(Header) + size));
    if (!h) return nullptr;
    h->size = size;
    live = live - old + size;
    peak = std::max(peak, live);
    return h + 1;
  }
};

static void measureJsonPeak(const std::string& json) {
  CountingAllocator oldAllocator;
  {
    JsonDocument doc(&oldAllocator);
    {
      JsonDocument filter(&oldAllocator);
      filter["version"] = true;
      filter["baseUrl"] = true;
      filter["scriptGroups"][0]["tag"] = true;
      filter["scriptGroups"][0]["label"] = true;
      filter["families"][0]["name"] = true;
      filter["families"][0]["description"] = true;
      filter["families"][0]["scripts"] = true;
      filter["families"][0]["files"][0]["name"] = true;
      filter["families"][0]["files"][0]["size"] = true;
      filter["families"][0]["files"][0]["crc32"] = true;
      assert(!deserializeJson(doc, json, DeserializationOption::Filter(filter)));
    }
    std::printf("old retained JSON bytes: %zu; old JSON peak bytes: %zu\n", oldAllocator.live, oldAllocator.peak);
  }
  CountingAllocator newAllocator;
  {
    JsonDocument metadata(&newAllocator);
    {
      JsonDocument filter(&newAllocator);
      filter["version"] = true;
      filter["baseUrl"] = true;
      filter["scriptGroups"][0]["tag"] = true;
      filter["scriptGroups"][0]["label"] = true;
      assert(!deserializeJson(metadata, json, DeserializationOption::Filter(filter)));
    }
    JsonDocument family(&newAllocator), filter(&newAllocator);
    filterFamily(filter);
    File file(json);
    assert(visitFontManifestFamilies(file, family, filter, [](JsonObject) { return true; }) ==
           FontManifestReadResult::Ok);
    std::printf("new retained JSON bytes: %zu; new JSON peak bytes: %zu; scanner bytes: %zu\n", newAllocator.live,
                newAllocator.peak, sizeof(StreamingJsonParser));
  }
}

static std::string filteredFamily(JsonObject family) {
  std::string result;
  serializeJson(family, result);
  return result;
}

static void compareToWholeDocument(const std::string& json) {
  JsonDocument whole, filter;
  filter["families"][0]["name"] = true;
  filter["families"][0]["description"] = true;
  filter["families"][0]["scripts"] = true;
  filter["families"][0]["files"][0]["name"] = true;
  filter["families"][0]["files"][0]["size"] = true;
  filter["families"][0]["files"][0]["crc32"] = true;
  assert(!deserializeJson(whole, json, DeserializationOption::Filter(filter)));
  std::vector<std::string> expected;
  for (JsonObject family : whole["families"].as<JsonArray>()) expected.push_back(filteredFamily(family));
  JsonDocument family, familyFilter;
  filterFamily(familyFilter);
  File file(json);
  std::vector<std::string> actual;
  assert(visitFontManifestFamilies(file, family, familyFilter, [&](JsonObject object) {
           actual.push_back(filteredFamily(object));
           return true;
         }) == FontManifestReadResult::Ok);
  assert(actual == expected);
}

int main(int argc, char** argv) {
  FontManifestList<int> list;
  assert(list.allocate(2));
  assert(list.push_back(11));
  assert(list.push_back(22));
  assert(!list.push_back(33));
  assert(list.size() == 2 && list[0] == 11 && list[1] == 22);
  list.clear();
  assert(list.empty() && list.push_back(44) && list[0] == 44);
  assert(!list.resize(3));
  assert(!list.allocate(std::numeric_limits<size_t>::max()));
  assert(list.empty());
  FontManifestList<char> impossible;
  failNextArrayAllocation = true;
  assert(!impossible.allocate(64));
  assert(impossible.empty());
  assert(!impossible.allocate(size_t{1} << 60));
  assert(impossible.empty());
  compareToWholeDocument(
      R"({"version":1,"families":[{"name":"A} [\"x\"]","description":"Smiley \ud83d\ude00","styles":["ignored"],"scripts":["latin"],"files":[{"name":"x.cpfont","size":42,"crc32":4294967295}]},{"files":[],"name":"B"}],"scriptGroups":[]})");
  compareToWholeDocument(R"({"families":[],"extra":{"families":[{"name":"ignored"}]}})");
  std::string generated = R"({"version":1,"families":[)";
  for (int i = 0; i < 200; ++i) {
    if (i) generated += ',';
    generated += "{\"name\":\"Font" + std::to_string(i) +
                 "\",\"scripts\":[\"latin\"],\"files\":[{\"name\":\"regular.cpfont\",\"size\":100,\"crc32\":123}]}";
  }
  generated += "]}";
  compareToWholeDocument(generated);
  if (argc > 1) {
    std::ifstream in(argv[1]);
    assert(in);
    const std::string live(std::istreambuf_iterator<char>(in), {});
    compareToWholeDocument(live);
    measureJsonPeak(live);
  }
  JsonDocument family, filter;
  filterFamily(filter);
  File shortReads(R"({"families":[{"name":"chunked"}]})");
  shortReads.maxRead_ = 3;
  unsigned shortReadFamilies = 0;
  assert(visitFontManifestFamilies(shortReads, family, filter, [&](JsonObject) {
           ++shortReadFamilies;
           return true;
         }) == FontManifestReadResult::Ok);
  assert(shortReadFamilies == 1);
  CountingAllocator failingAllocator;
  JsonDocument failingFamily(&failingAllocator);
  failingAllocator.fail = true;
  File oom(R"({"families":[{"name":"out of memory"}]})");
  assert(visitFontManifestFamilies(oom, failingFamily, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::OutOfMemory);
  File rejected(R"({"families":[{"name":"x"}]})");
  assert(visitFontManifestFamilies(rejected, family, filter, [](JsonObject) { return false; }) ==
         FontManifestReadResult::VisitorFailed);
  const std::string oversizedString = "{\"families\":[\"" + std::string(2500, 'x') + "\"]}";
  File oversizedStringFile(oversizedString);
  assert(visitFontManifestFamilies(oversizedStringFile, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::Invalid);
  const std::string oversizedNumber = "{\"families\":[" + std::string(2500, '1') + "]}";
  File oversizedNumberFile(oversizedNumber);
  assert(visitFontManifestFamilies(oversizedNumberFile, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::Invalid);
  const std::string oversizedKey = "{\"families\":[],\"" + std::string(2500, 'x') + "\":[{}]}";
  File oversizedKeyFile(oversizedKey);
  assert(visitFontManifestFamilies(oversizedKeyFile, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::Ok);
  File invalidType(R"({"families":[4]})");
  assert(visitFontManifestFamilies(invalidType, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::Invalid);
  File duplicate(R"({"families":[],"families":[]})");
  assert(visitFontManifestFamilies(duplicate, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::Invalid);
  File truncated(R"({"families":[{"name":"x"})");
  assert(visitFontManifestFamilies(truncated, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::Invalid);
  File seekError(R"({"families":[]})");
  seekError.failSeek_ = true;
  assert(visitFontManifestFamilies(seekError, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::IoError);
  File familySeekError(R"({"families":[{"name":"x"}]})");
  familySeekError.failSeekAfter_ = 1;
  assert(visitFontManifestFamilies(familySeekError, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::IoError);
  File familyReadError(R"({"families":[{"name":"x"}]})");
  familyReadError.failReadAfter_ = 1;
  assert(visitFontManifestFamilies(familyReadError, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::IoError);
  File readError(R"({"families":[]})");
  readError.failRead_ = true;
  assert(visitFontManifestFamilies(readError, family, filter, [](JsonObject) { return true; }) ==
         FontManifestReadResult::IoError);
  std::puts("font manifest streaming tests passed");
}
