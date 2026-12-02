#include "MarkdownToHtml.h"

#include <Utf8.h>

#include <algorithm>
#include <cstdio>

namespace {
constexpr std::string_view NBSP = "&#160;";
constexpr uint16_t MAX_HEADINGS = 128;  // A single Markdown spine owns the whole anchor map.
constexpr size_t MAX_TITLE_BYTES = 192;

bool space(char c) { return c == ' ' || c == '\t'; }

bool letterOrDigit(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

size_t run(std::string_view text, const char sign) {
  const auto end = text.find_first_not_of(sign);
  return end == std::string_view::npos ? text.size() : end;
}

std::string_view withoutIndent(std::string_view text) {
  while (!text.empty()) {
    if (space(text.front())) {
      text.remove_prefix(1);
    } else if (text.starts_with(NBSP)) {
      text.remove_prefix(NBSP.size());
    } else {
      break;
    }
  }
  return text;
}

void appendTitle(std::string& title, std::string_view text) {
  struct Entity {
    std::string_view code;
    char replacement;
  };
  constexpr Entity ENTITIES[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {NBSP, ' '}};
  while (!text.empty() && title.size() < MAX_TITLE_BYTES) {
    const auto value = std::find_if(std::begin(ENTITIES), std::end(ENTITIES),
                                    [text](const Entity& e) { return text.starts_with(e.code); });
    if (value != std::end(ENTITIES)) {
      title.push_back(value->replacement);
      text.remove_prefix(value->code.size());
    } else {
      const auto* begin = reinterpret_cast<const unsigned char*>(text.data());
      const auto* end = begin;
      utf8NextCodepoint(&end);
      const size_t bytes = end - begin;
      if (bytes > MAX_TITLE_BYTES - title.size()) break;
      title.append(text.substr(0, bytes));
      text.remove_prefix(bytes);
    }
  }
}

struct Inline {
  std::string_view marker;
  std::string_view open;
  std::string_view close;
};
constexpr Inline INLINE[] = {
    {"**", "<strong>", "</strong>"}, {"__", "<strong>", "</strong>"}, {"*", "<em>", "</em>"},
    {"_", "<em>", "</em>"},          {"`", "<code>", "</code>"},
};
}  // namespace

void MarkdownToHtml::write(const std::string_view text) {
  if (text.empty()) return;
  out.write(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

void MarkdownToHtml::hidden(const std::string_view text) {
  if (text.empty()) return;
  // The reader counts text in hidden spans for source positions. Retaining
  // the consumed syntax here keeps old plain-Markdown offsets meaningful.
  write("<span hidden=\"hidden\">");
  write(text);
  write("</span>");
}

void MarkdownToHtml::inlineText(std::string_view text, std::string* title, const unsigned depth) {
  const auto literal = [this, title](const std::string_view part) {
    write(part);
    if (title) appendTitle(*title, part);
  };
  if (depth == 2) {
    literal(text);
    return;
  }
  size_t start = 0;
  for (size_t i = 0; i < text.size();) {
    if (text[i] == '\\' && i + 1 < text.size() &&
        std::string_view("\\`*_[]#").find(text[i + 1]) != std::string_view::npos) {
      literal(text.substr(start, i - start));
      hidden(text.substr(i, 1));
      literal(text.substr(i + 1, 1));
      start = i += 2;
      continue;
    }
    const auto tail = text.substr(i);
    bool formatted = false;
    for (const auto& pair : INLINE) {
      const size_t length = pair.marker.size();
      if (!tail.starts_with(pair.marker) || length >= tail.size() || space(tail[length])) continue;
      if (pair.marker.front() == '_' && i > 0 && letterOrDigit(text[i - 1])) continue;
      const size_t close = tail.find(pair.marker, length);
      if (close == std::string_view::npos || close == length || space(tail[close - 1])) continue;
      if (pair.marker.front() == '_' && close + length < tail.size() && letterOrDigit(tail[close + length])) continue;
      literal(text.substr(start, i - start));
      hidden(pair.marker);
      write(pair.open);
      const auto content = tail.substr(length, close - length);
      if (pair.marker.front() == '`') {
        literal(content);
      } else {
        inlineText(content, title, depth + 1);
      }
      write(pair.close);
      hidden(pair.marker);
      start = i += close + length;
      formatted = true;
      break;
    }
    if (!formatted) ++i;
  }
  literal(text.substr(start));
}

void MarkdownToHtml::closeBlock() {
  switch (block) {
    case Block::None:
      break;
    case Block::Paragraph:
      write("</p>");
      break;
    case Block::BulletList:
      write("</ul>");
      break;
    case Block::NumberList:
      write("</ol>");
      break;
    case Block::Quote:
      write("</blockquote>");
      break;
    case Block::Code:
      write("</pre>");
      break;
  }
  block = Block::None;
}

void MarkdownToHtml::selectBlock(const Block next) {
  if (block == next) {
    if (block == Block::Paragraph || block == Block::Quote) write("<br />");
    return;
  }
  closeBlock();
  block = next;
  switch (next) {
    case Block::None:
      break;
    case Block::Paragraph:
      write("<p>");
      break;
    case Block::BulletList:
      write("<ul>");
      break;
    case Block::NumberList:
      write("<ol>");
      break;
    case Block::Quote:
      write("<blockquote>");
      break;
    case Block::Code:
      write("<pre>");
      break;
  }
}

void MarkdownToHtml::headingLine(const std::string_view marker, const std::string_view content, const uint8_t level) {
  closeBlock();
  char name[3] = {'h', static_cast<char>('0' + level), '\0'};
  char anchor[12]{};
  if (headings < MAX_HEADINGS) snprintf(anchor, sizeof(anchor), "md-%u", static_cast<unsigned>(++headings));
  write("<");
  write(name);
  if (*anchor) {
    write(" id=\"");
    write(anchor);
    write("\"");
  }
  write(">");
  hidden(marker);
  std::string title;
  inlineText(content, heading && *anchor ? &title : nullptr);
  write("</");
  write(name);
  write(">");
  if (!title.empty()) heading(context, title, anchor, level);
}

void MarkdownToHtml::blockLine(const std::string_view text) {
  const auto content = withoutIndent(text);
  const size_t indent = text.size() - content.size();
  const char first = content.empty() ? '\0' : content.front();
  const size_t signs = run(content, first);
  if (block == Block::Code) {
    if (first == fence && signs >= fenceLength && withoutIndent(content.substr(signs)).empty()) {
      hidden(text);
      closeBlock();
    } else {
      write(text);
      write("<br />");
    }
    return;
  }
  if (content.empty()) {
    closeBlock();
    hidden(text);
    return;
  }
  if ((first == '`' || first == '~') && signs >= 3) {
    selectBlock(Block::Code);
    fence = first;
    fenceLength = signs;
    hidden(text);
    return;
  }
  if (first == '#' && signs <= 6 && signs < content.size() && space(content[signs])) {
    const auto body = withoutIndent(content.substr(signs));
    if (!body.empty()) {
      headingLine(text.substr(0, text.size() - body.size()), body, static_cast<uint8_t>(signs));
      return;
    }
  }
  if ((first == '-' || first == '*' || first == '_') && signs >= 3 && withoutIndent(content.substr(signs)).empty()) {
    closeBlock();
    hidden(text);
    write("<hr />");
    return;
  }
  if (content.starts_with("&gt;") && (content.size() == 4 || space(content[4]))) {
    selectBlock(Block::Quote);
    const auto body = withoutIndent(content.substr(4));
    hidden(text.substr(0, text.size() - body.size()));
    inlineText(body);
    return;
  }
  size_t digits = 0;
  while (digits < content.size() && digits < 9 && content[digits] >= '0' && content[digits] <= '9') ++digits;
  const bool numbered = digits > 0 && digits + 1 < content.size() &&
                        (content[digits] == '.' || content[digits] == ')') && space(content[digits + 1]);
  const bool bullet = (first == '-' || first == '+' || first == '*') && content.size() > 1 && space(content[1]);
  if (numbered || bullet) {
    selectBlock(numbered ? Block::NumberList : Block::BulletList);
    const auto body = withoutIndent(content.substr(numbered ? digits + 1 : 1));
    write("<li>");
    hidden(text.substr(0, text.size() - body.size()));
    inlineText(body);
    write("</li>");
    return;
  }
  selectBlock(Block::Paragraph);
  write(text.substr(0, indent));
  inlineText(content);
}

void MarkdownToHtml::append(const uint8_t byte) {
  if (used == line.size() && !literalLine) {
    if (block != Block::Code) selectBlock(Block::Paragraph);
    write(std::string_view(line.data(), used));
    literalLine = true;
  }
  if (literalLine) {
    out.write(byte);
  } else {
    line[used++] = static_cast<char>(byte);
  }
}

void MarkdownToHtml::endLine() {
  if (literalLine) {
    if (block == Block::Code) write("<br />");
  } else {
    blockLine(std::string_view(line.data(), used));
  }
  used = 0;
  literalLine = false;
}

void MarkdownToHtml::finish() {
  if (used > 0) endLine();
  closeBlock();
}
