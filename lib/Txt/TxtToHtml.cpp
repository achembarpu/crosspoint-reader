#include "TxtToHtml.h"

#include <FsHelpers.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>

namespace {
class BufferedOutput final : public Print {
 public:
  BufferedOutput(Print& destination, uint8_t* buffer, const size_t capacity)
      : destination(destination), buffer(buffer), capacity(capacity) {}

  size_t write(uint8_t value) override {
    if (!good) return 0;
    buffer[used++] = value;
    if (used == capacity) flushOutput();
    return good ? 1 : 0;
  }
  size_t write(const uint8_t* data, const size_t size) override {
    size_t written = 0;
    while (written < size && good) {
      const size_t count = std::min(size - written, capacity - used);
      std::memcpy(buffer + used, data + written, count);
      used += count;
      written += count;
      if (used == capacity) flushOutput();
    }
    return written;
  }
  void append(const std::string_view text) { write(reinterpret_cast<const uint8_t*>(text.data()), text.size()); }
  bool flushOutput() {
    if (used > 0) {
      good = destination.write(buffer, used) == used && good;
      used = 0;
    }
    return good;
  }

 private:
  Print& destination;
  uint8_t* buffer;
  size_t capacity;
  size_t used = 0;
  bool good = true;
};
}  // namespace

const char* TxtToHtml::cacheVersionTag(std::string_view filename) {
  return FsHelpers::hasMarkdownExtension(filename) ? "<!-- MD_CACHE_VERSION: 3 -->" : "<!-- TXT_CACHE_VERSION: 2 -->";
}

size_t TxtToHtml::escapedHtmlSize(const std::string_view text) {
  size_t size = 0;
  for (const char c : text) {
    size += c == '&' ? 5 : (c == '<' || c == '>') ? 4 : 1;
  }
  return size;
}

void TxtToHtml::appendEscapedHtml(std::string& out, const std::string_view text) {
  TxtToHtml::streamEscapedHtml([&out](std::string_view fragment) { out.append(fragment); }, text);
}

bool TxtToHtml::stream(std::string_view filename, void* readerCtx, int (*readFn)(void* ctx, uint8_t* buf, size_t size),
                       Print& out, MarkdownToHtml::Heading heading, void* headingContext) {
  constexpr size_t IN_BUF_SIZE = 8192;
  constexpr size_t OUT_BUF_SIZE = 8192;

  auto inBuf = makeUniqueNoThrow<uint8_t[]>(IN_BUF_SIZE);
  auto outBuf = makeUniqueNoThrow<uint8_t[]>(OUT_BUF_SIZE);
  if (!inBuf || !outBuf) {
    LOG_ERR("TXT", "OOM: TXT/MD HTML streaming buffers");
    return false;
  }

  BufferedOutput output(out, outBuf.get(), OUT_BUF_SIZE);
  std::unique_ptr<MarkdownToHtml> markdown;
  if (FsHelpers::hasMarkdownExtension(filename)) {
    markdown = makeUniqueNoThrow<MarkdownToHtml>(output, heading, headingContext);
    if (!markdown) return false;
  }
  output.append("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n");
  output.append(cacheVersionTag(filename));
  output.append("\n<!DOCTYPE html>\n<html>\n<head><title>");
  std::string title = FsHelpers::getFileNameWithoutExtension(filename);
  TxtToHtml::streamEscapedHtml([&output](std::string_view text) { output.append(text); }, title);
  output.append("</title></head>\n<body>\n");

  const auto writeByte = [&markdown, &output](uint8_t b) {
    if (markdown)
      markdown->append(b);
    else
      output.write(b);
  };
  const auto writeStr = [&markdown, &output](std::string_view text) {
    if (markdown) {
      for (const uint8_t byte : text) markdown->append(byte);
    } else {
      output.append(text);
    }
  };

  bool isStart = true;
  bool atLineStart = true;
  size_t pendingSpaces = 0;
  int bytesRead = 0;

  // The output is declared UTF-8 and expat stops at the first byte that is not
  // valid UTF-8 or not an XML character, so a sequence is only copied once it
  // is complete and valid; anything else becomes U+FFFD. Sequences may span reads.
  uint8_t seq[4];
  size_t seqLen = 0;
  size_t seqNeed = 0;
  uint32_t cp = 0;
  auto writeReplacement = [&]() { writeStr("\xEF\xBF\xBD"); };
  auto abandonSequence = [&]() {
    if (seqNeed > 0) writeReplacement();
    seqLen = seqNeed = 0;
  };

  while ((bytesRead = readFn(readerCtx, inBuf.get(), IN_BUF_SIZE)) > 0) {
    int startIdx = 0;
    if (isStart) {
      isStart = false;
      if (bytesRead >= 3 && inBuf[0] == 0xEF && inBuf[1] == 0xBB && inBuf[2] == 0xBF) {
        startIdx = 3;
      }
    }

    for (int i = startIdx; i < bytesRead; i++) {
      uint8_t b = inBuf[i];
      if (seqNeed > 0) {
        if ((b & 0xC0) == 0x80) {
          seq[seqLen++] = b;
          cp = (cp << 6) | (b & 0x3F);
          if (seqLen == seqNeed) {
            const uint32_t minimum = seqNeed == 2 ? 0x80 : seqNeed == 3 ? 0x800 : 0x10000;
            const bool valid =
                cp >= minimum && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF) && cp != 0xFFFE && cp != 0xFFFF;
            if (valid) {
              for (size_t k = 0; k < seqLen; k++) writeByte(seq[k]);
            } else {
              writeReplacement();
            }
            seqLen = seqNeed = 0;
          }
          continue;
        }
        abandonSequence();  // then handle `b` on its own
      }
      if (b == '\r') continue;

      if (b == '\n') {
        pendingSpaces = 0;
        if (markdown)
          markdown->endLine();
        else
          output.append("<br />");
        atLineStart = true;
        continue;
      }

      if (b == ' ') {
        if (atLineStart) {
          writeStr("&#160;");
        } else {
          pendingSpaces++;
        }
        continue;
      }

      if (pendingSpaces > 0) {
        for (size_t s = 0; s < pendingSpaces - 1; s++) {
          writeStr("&#160;");
        }
        writeByte(' ');
        pendingSpaces = 0;
      }
      atLineStart = false;

      if (b == '&' || b == '<' || b == '>') {
        const char special = static_cast<char>(b);
        TxtToHtml::streamEscapedHtml(writeStr, std::string_view(&special, 1));
      } else if (b < 0x20 && b != '\t') {
        writeByte(' ');
      } else if (b < 0x80) {
        writeByte(b);
      } else if (b >= 0xC2 && b <= 0xF4) {
        seq[0] = b;
        seqLen = 1;
        seqNeed = b <= 0xDF ? 2 : b <= 0xEF ? 3 : 4;
        cp = b & (b <= 0xDF ? 0x1F : b <= 0xEF ? 0x0F : 0x07);
      } else {
        writeReplacement();
      }
    }
  }
  abandonSequence();

  if (bytesRead < 0) {
    LOG_ERR("TXT", "Read error while streaming TXT/MD: %.*s", static_cast<int>(filename.size()), filename.data());
    return false;
  }

  if (markdown) markdown->finish();
  output.append("\n</body>\n</html>\n");
  if (!output.flushOutput()) {
    LOG_ERR("TXT", "Failed to stream complete HTML (write error or disk full)");
    return false;
  }
  return true;
}

bool TxtToHtml::stream(std::string_view filename, std::string_view content, Print& out) {
  struct ViewReader {
    std::string_view s;
    size_t pos = 0;
  } reader{content, 0};

  return stream(
      filename, &reader,
      [](void* ctx, uint8_t* buf, size_t size) -> int {
        auto* r = static_cast<ViewReader*>(ctx);
        if (r->pos >= r->s.size()) return 0;
        const size_t n = std::min(size, r->s.size() - r->pos);
        memcpy(buf, r->s.data() + r->pos, n);
        r->pos += n;
        return static_cast<int>(n);
      },
      out);
}
