#pragma once

#include <Print.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

class MarkdownToHtml {
 public:
  using Heading = void (*)(void*, const std::string& title, const char* anchor, uint8_t level);

  MarkdownToHtml(Print& out, Heading heading, void* context) : out(out), heading(heading), context(context) {}

  // Input has already been validated as UTF-8 and escaped for XHTML text.
  void append(uint8_t byte);
  void endLine();
  void finish();

 private:
  enum class Block { None, Paragraph, BulletList, NumberList, Quote, Code };

  void write(std::string_view text);
  void hidden(std::string_view text);
  void inlineText(std::string_view text, std::string* title = nullptr, unsigned depth = 0);
  void blockLine(std::string_view text);
  void selectBlock(Block next);
  void closeBlock();
  void headingLine(std::string_view marker, std::string_view content, uint8_t level);

  Print& out;
  Heading heading;
  void* context;
  // Oversized lines stream as literal text so breaking a buffer does not
  // split a UTF-8 character, entity or a Markdown delimiter in the XHTML.
  std::array<char, 2048> line;
  size_t used = 0;
  bool literalLine = false;
  Block block = Block::None;
  char fence = '\0';
  size_t fenceLength = 0;
  uint16_t headings = 0;
};
