#include "LegacyImageSource.h"

#include <Epub.h>
#include <Print.h>
#include <expat.h>

#include <climits>
#include <cstring>
#include <memory>
#include <new>

namespace legacyImageSource {
namespace {
// ZIP entry names are already bounded by the ZIP reader. Keep migration's
// transient path storage bounded too; an oversized path remains unresolved.
constexpr size_t PATH_CAPACITY = 512;
constexpr size_t RAW_PATH_LIMIT = 4096;

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Matches FsHelpers::normalisePath(decodeUriEscapes(base + href)), including
// fragment removal, empty segments, '..', and a literal '.' component.
bool normalize(const std::string& spine, const char* href, char* out, size_t& length) {
  const size_t slash = spine.rfind('/');
  const size_t baseLength = slash == std::string::npos ? 0 : slash + 1;
  const size_t hrefLength = std::strcspn(href, "#");
  if (baseLength > RAW_PATH_LIMIT || hrefLength > RAW_PATH_LIMIT - baseLength) return false;
  const size_t total = baseLength + hrefLength;
  const auto rawAt = [&](size_t i) { return i < baseLength ? spine[i] : href[i - baseLength]; };
  length = 0;
  size_t beforeComponent = 0;
  size_t componentStart = 0;
  bool hasComponent = false;
  for (size_t i = 0; i <= total;) {
    char c = '/';
    if (i < total) {
      c = rawAt(i++);
      if (c == '%' && i + 1 < total) {
        const int hi = hexValue(rawAt(i));
        const int lo = hexValue(rawAt(i + 1));
        if (hi >= 0 && lo >= 0) {
          c = static_cast<char>((hi << 4) | lo);
          i += 2;
        }
      }
    } else {
      ++i;  // Flush the last component.
    }
    if (c == '/') {
      if (hasComponent && length - componentStart == 2 && out[componentStart] == '.' &&
          out[componentStart + 1] == '.') {
        length = beforeComponent;
        while (length > 0 && out[length - 1] != '/') --length;
        if (length > 0) --length;
      }
      hasComponent = false;
      continue;
    }
    if (!hasComponent) {
      beforeComponent = length;
      if (length > 0) {
        if (length == PATH_CAPACITY) return false;
        out[length++] = '/';
      }
      componentStart = length;
      hasComponent = true;
    }
    if (length == PATH_CAPACITY) return false;
    out[length++] = c;
  }
  return true;
}

class SourceScanner final : public Print {
 public:
  SourceScanner(XML_Parser parser, const std::string& spine, const std::string& target, char* pathBuffer,
                void (*yield)(void*), void* yieldContext)
      : parser_(parser),
        spine_(spine),
        target_(target),
        pathBuffer_(pathBuffer),
        yield_(yield),
        yieldContext_(yieldContext) {}

  size_t write(uint8_t byte) override { return write(&byte, 1); }

  size_t write(const uint8_t* data, size_t size) override {
    if (yield_) yield_(yieldContext_);
    if (failed_ || size > INT_MAX ||
        XML_Parse(parser_, reinterpret_cast<const char*>(data), static_cast<int>(size), 0) != XML_STATUS_OK) {
      failed_ = true;
      return 0;
    }
    return size;
  }

  bool finish() { return !failed_ && XML_Parse(parser_, "", 0, 1) == XML_STATUS_OK && matchCount_ == 1; }

  ImageSourcePosition position() const { return position_; }

  static void XMLCALL start(void* context, const XML_Char* name, const XML_Char** attributes) {
    auto& self = *static_cast<SourceScanner*>(context);
    if (std::strcmp(name, "img") != 0 && std::strcmp(name, "image") != 0) return;
    const XML_Index index = XML_GetCurrentByteIndex(self.parser_);
    if (index != self.lastIndex_) {
      self.lastIndex_ = index;
      self.occurrence_ = 0;
    }
    if (index < 0 || static_cast<uint64_t>(index) > UINT32_MAX || self.occurrence_ > UINT32_MAX) {
      self.fail();
      return;
    }
    const auto occurrence = static_cast<uint32_t>(self.occurrence_++);
    const char* source = "";
    if (attributes) {
      for (size_t i = 0; attributes[i]; i += 2) {
        if (std::strcmp(attributes[i], "src") == 0) {
          source = attributes[i + 1];
        } else if (!*source &&
                   (std::strcmp(attributes[i], "href") == 0 || std::strcmp(attributes[i], "xlink:href") == 0)) {
          source = attributes[i + 1];
        }
      }
    }
    if (!*source) return;
    size_t length = 0;
    if (!normalize(self.spine_, source, self.pathBuffer_, length)) {
      self.fail();
      return;
    }
    if (length == self.target_.size() && std::memcmp(self.pathBuffer_, self.target_.data(), length) == 0) {
      self.position_ = {static_cast<uint32_t>(index), occurrence};
      if (++self.matchCount_ > 1) self.fail();
    }
  }

  static void XMLCALL ignoreDefault(void*, const XML_Char*, int) {}

 private:
  void fail() {
    failed_ = true;
    XML_StopParser(parser_, XML_FALSE);
  }

  XML_Parser parser_;
  const std::string& spine_;
  const std::string& target_;
  char* pathBuffer_;
  void (*yield_)(void*);
  void* yieldContext_;
  XML_Index lastIndex_ = -1;
  uint64_t occurrence_ = 0;
  ImageSourcePosition position_{};
  unsigned int matchCount_ = 0;
  bool failed_ = false;
};
}  // namespace

std::optional<ImageSourcePosition> findUnique(const Epub& epub, const std::string& spineHref,
                                              const std::string& imageSourceHref, void (*yield)(void*),
                                              void* yieldContext) {
  if (spineHref.empty() || imageSourceHref.empty() || imageSourceHref.size() > PATH_CAPACITY) return std::nullopt;
  std::unique_ptr<char[]> buffer(new (std::nothrow) char[PATH_CAPACITY]);
  if (!buffer) return std::nullopt;
  XML_Parser parser = XML_ParserCreate(nullptr);
  if (!parser) return std::nullopt;
  SourceScanner scanner(parser, spineHref, imageSourceHref, buffer.get(), yield, yieldContext);
  XML_SetUserData(parser, &scanner);
  XML_SetDefaultHandlerExpand(parser, SourceScanner::ignoreDefault);
  XML_SetElementHandler(parser, SourceScanner::start, nullptr);
  const bool streamed = epub.readItemContentsToStream(spineHref, scanner, 1024);
  const bool found = streamed && scanner.finish();
  const auto position = scanner.position();
  XML_ParserFree(parser);
  return found ? std::optional<ImageSourcePosition>(position) : std::nullopt;
}
}  // namespace legacyImageSource
