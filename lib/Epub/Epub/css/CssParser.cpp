#include "CssParser.h"
#include "CssCacheTransaction.h"
#include "CssExactAncestors.h"
#include "PublisherFontCache.h"

#include <AsciiText.h>
#include <BufferedFile.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_random.h>
#include <esp_rom_crc.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <string_view>

namespace {

// Stack-allocated string buffer to avoid heap reallocations during parsing
// Provides string-like interface with fixed capacity
struct StackBuffer {
  static constexpr size_t CAPACITY = 1024;
  char data[CAPACITY];
  size_t len = 0;

  bool push_back(char c) {
    if (len >= CAPACITY) return false;
    data[len++] = c;
    return true;
  }

  void clear() { len = 0; }
  bool empty() const { return len == 0; }
  size_t size() const { return len; }

  // Get string view of current content (zero-copy)
  std::string_view view() const { return std::string_view(data, len); }
  operator std::string_view() const noexcept { return view(); }
};

// Buffer size for reading CSS files
constexpr size_t READ_BUFFER_SIZE = 512;

// Flat rule-store caps. The index is 12KB at MAX_RULES, selector text is
// bounded to 32KB, and deduplicated style bodies are bounded to about 26KB.
constexpr size_t MAX_RULES = 1500;
constexpr size_t SELECTOR_POOL_CAP = 32 * 1024;
constexpr size_t MAX_UNIQUE_STYLES = 256;

// Maximum length for a single selector string
// Prevents parsing of extremely long or malformed selectors
constexpr size_t MAX_SELECTOR_LENGTH = 256;

// Separates a stored key's subject compound from its ancestor part. It sorts
// below every selector character, so all contextual rules for one subject are
// contiguous directly after the subject's own entry.
constexpr std::string_view CONTEXT_SEPARATOR{"\x1f", 1};
constexpr std::string_view ID_MARKER = "#";
constexpr std::string_view CLASS_MARKER = ".";
constexpr std::string_view FIRST_LETTER_MARKER = "::first-letter";
// A stored key is the (reordered) selector plus the context separator.
constexpr size_t MAX_STORED_KEY_LENGTH = MAX_SELECTOR_LENGTH + 1;

// Element classes considered per lookup; compound-class subsets use only the first few.
constexpr size_t MAX_ELEMENT_CLASSES = 8;
constexpr size_t MAX_COMPOUND_SUBSET_CLASSES = 4;
constexpr size_t MAX_STYLE_MATCHES = 16;

constexpr char asciiToLower(const char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

// Case-insensitive equality on ASCII. lowercaseKeyword MUST already be
// lowercase; CSS keywords are ASCII by spec so byte-wise tolower is safe.
constexpr bool iequalsAscii(std::string_view value, std::string_view lowercaseKeyword) {
  return std::equal(value.begin(), value.end(), lowercaseKeyword.begin(), lowercaseKeyword.end(),
                    [](char a, char b) { return asciiToLower(a) == b; });
}

constexpr bool isIdentChar(const char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
         static_cast<unsigned char>(c) >= 0x80;
}

bool lessIgnoringAsciiCase(const std::string_view a, const std::string_view b) {
  return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](const char x, const char y) {
    return static_cast<unsigned char>(asciiToLower(x)) < static_cast<unsigned char>(asciiToLower(y));
  });
}

void sortIgnoringAsciiCase(std::string_view* items, const size_t count) {
  std::sort(items, items + count, lessIgnoringAsciiCase);
}

// FNV-1a over lowercase ASCII. Never 0, so 0 can mean "absent".
uint32_t hashIgnoringAsciiCase(const std::string_view s) {
  uint32_t hash = 2166136261u;
  for (const char c : s) {
    hash ^= static_cast<unsigned char>(asciiToLower(c));
    hash *= 16777619u;
  }
  return hash ? hash : 1;
}

// One compound selector: optional element (empty = any), optional #id, classes.
struct CompoundSelector {
  std::string_view tag;
  std::string_view id;
  std::string_view classes[CssAncestor::MAX_CLASSES];
  uint8_t classCount = 0;

  [[nodiscard]] bool empty() const { return tag.empty() && id.empty() && classCount == 0; }
};

// Parses "p", "*", ".a.b", "p#id.a". Rejects everything else.
bool parseCompound(const std::string_view text, CompoundSelector& out) {
  out = CompoundSelector{};
  if (text.empty()) return false;
  size_t i = 0;
  if (text[0] == '*') {
    i = 1;
  } else {
    while (i < text.size() && isIdentChar(text[i])) ++i;
    out.tag = text.substr(0, i);
  }
  while (i < text.size()) {
    const char marker = text[i++];
    const size_t start = i;
    while (i < text.size() && isIdentChar(text[i])) ++i;
    const std::string_view name = text.substr(start, i - start);
    if (name.empty()) return false;
    if (marker == '#' && out.id.empty()) {
      out.id = name;
    } else if (marker == '.' && out.classCount < CssAncestor::MAX_CLASSES) {
      out.classes[out.classCount++] = name;
    } else {
      return false;
    }
  }
  return true;
}

// Splits the trailing compound off `text`, leaving what precedes it (including the combinator).
std::string_view popTrailingCompound(std::string_view& text) {
  size_t start = text.size();
  while (start > 0 && !isAsciiWhitespace(text[start - 1]) && text[start - 1] != '>') --start;
  const std::string_view compound = text.substr(start);
  text = text.substr(0, start);
  return compound;
}

// Strips a trailing combinator; returns true when it was a child combinator ('>').
bool popTrailingCombinator(std::string_view& text) {
  bool child = false;
  while (!text.empty() && (isAsciiWhitespace(text.back()) || text.back() == '>')) {
    child = child || text.back() == '>';
    text.remove_suffix(1);
  }
  return child;
}

bool compoundMatches(const CompoundSelector& compound, const CssAncestor& ancestor) {
  if (!compound.tag.empty() && hashIgnoringAsciiCase(compound.tag) != ancestor.tagHash) return false;
  if (!compound.id.empty() && hashIgnoringAsciiCase(compound.id) != ancestor.idHash) return false;
  for (uint8_t i = 0; i < compound.classCount; ++i) {
    const uint32_t hash = hashIgnoringAsciiCase(compound.classes[i]);
    const uint32_t* end = ancestor.classHashes + ancestor.classCount;
    if (std::find(ancestor.classHashes, end, hash) == end) return false;
  }
  return true;
}

bool compoundMatchesExact(const CompoundSelector& compound, const CssExactAncestors& ancestors, size_t index) {
  const auto same = [](std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i)
      if (asciiToLower(left[i]) != asciiToLower(right[i])) return false;
    return true;
  };
  if (!compound.tag.empty() && !same(compound.tag, ancestors.tag(index))) return false;
  if (!compound.id.empty() && !same(compound.id, ancestors.id(index))) return false;
  for (uint8_t i = 0; i < compound.classCount; ++i) {
    bool found = false;
    for (size_t j = 0; j < ancestors.classCount(index); ++j)
      found |= same(compound.classes[i], ancestors.classAt(index, j));
    if (!found) return false;
  }
  return true;
}

// Match a contiguous chain of child combinators at one ancestor position.
// Leave context and candidates at the next descendant step on success.
bool matchChildChain(std::string_view& context, const CssAncestor* ancestors, size_t& candidates,
                     const CssExactAncestors* exact) {
  do {
    CompoundSelector compound;
    if (!parseCompound(popTrailingCompound(context), compound) || candidates == 0 ||
        !(exact ? compoundMatchesExact(compound, *exact, candidates - 1)
                : compoundMatches(compound, ancestors[candidates - 1]))) {
      return false;
    }
    --candidates;
  } while (popTrailingCombinator(context) && !context.empty());
  return true;
}

// Match right to left, retrying a whole child chain at each descendant candidate.
bool ancestorsMatch(std::string_view context, const CssAncestor* ancestors, size_t candidates,
                    const CssExactAncestors* exact) {
  bool child = popTrailingCombinator(context);
  while (!context.empty()) {
    std::string_view remaining = context;
    size_t remainingCandidates = candidates;
    if (matchChildChain(remaining, ancestors, remainingCandidates, exact)) {
      context = remaining;
      candidates = remainingCandidates;
      child = false;
    } else {
      if (child || candidates == 0) return false;
      --candidates;
    }
  }
  return true;
}

// Specificity packed as ids << 16 | classes << 8 | elements.
constexpr uint32_t packSpecificity(const uint32_t ids, const uint32_t classes, const uint32_t elements) {
  return ids << 16 | classes << 8 | elements;
}

uint32_t contextSpecificity(std::string_view context) {
  uint32_t specificity = 0;
  while (true) {
    popTrailingCombinator(context);
    if (context.empty()) return specificity;
    CompoundSelector compound;
    if (!parseCompound(popTrailingCompound(context), compound)) return specificity;
    specificity += packSpecificity(compound.id.empty() ? 0 : 1, compound.classCount, compound.tag.empty() ? 0 : 1);
  }
}

// Walk s and invoke fn(token) for each non-empty run between delimiters.
// Tokens are boundary-trimmed and yielded as string_views into s; no
// allocation. Runs of consecutive delimiters coalesce — no empty tokens are
// emitted. `isDelimiter` is invoked once per character.
template <typename Pred, typename F>
void forEachDelimitedToken(std::string_view s, Pred isDelimiter, F&& fn) {
  size_t start = 0;
  for (size_t i = 0; i <= s.size(); ++i) {
    if (i == s.size() || isDelimiter(s[i])) {
      const std::string_view trimmed = trimAsciiWhitespace(s.substr(start, i - start));
      if (!trimmed.empty()) {
        fn(trimmed);
      }
      start = i + 1;
    }
  }
}

// Parse the entirety of s as a number into `out`. Accepts an optional leading
// '+' (which std::from_chars rejects by spec) so callers can pass CSS-style
// signed numbers without manual trimming. Returns false on empty input, a
// non-numeric suffix, or any from_chars error.
template <typename T>
bool tryParseNumber(std::string_view s, T& out) {
  const char* begin = s.data();
  const char* end = s.data() + s.size();
  if (begin < end && *begin == '+') ++begin;
  const auto r = std::from_chars(begin, end, out);
  return r.ec == std::errc{} && r.ptr == end;
}

// Collect up to 4 whitespace-separated tokens for a CSS edge-value shorthand
// (margin, padding, and the border-* family). Returns the number of tokens
// written; extras are silently dropped. Callers apply the 1/2/3/4-value
// fallback rule using the returned count.
size_t collectEdgeValueTokens(std::string_view s, std::string_view (&out)[4]) {
  size_t count = 0;
  forEachDelimitedToken(s, isAsciiWhitespace, [&](std::string_view tok) {
    if (count < 4) out[count++] = tok;
  });
  return count;
}

// True for the (page-)break-before/after values that force a new page.
bool interpretForcedBreak(const std::string_view value) {
  return iequalsAscii(value, "always") || iequalsAscii(value, "page") || iequalsAscii(value, "left") ||
         iequalsAscii(value, "right") || iequalsAscii(value, "recto") || iequalsAscii(value, "verso");
}

// CSS pixels for a border width token (thin/medium/thick or a length); false if not a width.
bool interpretBorderWidth(const std::string_view token, uint8_t& out) {
  static constexpr std::string_view KEYWORDS[] = {"thin", "medium", "thick"};
  for (uint8_t i = 0; i < std::size(KEYWORDS); ++i) {
    if (iequalsAscii(token, KEYWORDS[i])) {
      out = i + 1;
      return true;
    }
  }
  size_t unitStart = token.size();
  for (size_t i = 0; i < token.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(token[i])) && token[i] != '.') {
      unitStart = i;
      break;
    }
  }
  float number = 0;
  if (unitStart == 0 || !tryParseNumber(token.substr(0, unitStart), number)) return false;
  const std::string_view unit = token.substr(unitStart);
  if (iequalsAscii(unit, "pt")) {
    number = number * 4.0f / 3.0f;
  } else if (iequalsAscii(unit, "em") || iequalsAscii(unit, "rem")) {
    number *= 16.0f;
  } else if (!unit.empty() && !iequalsAscii(unit, "px")) {
    return false;
  }
  // Hairlines stay visible; very thick borders are capped.
  out = number <= 0 ? 0 : static_cast<uint8_t>(std::clamp(number + 0.5f, 1.0f, 16.0f));
  return true;
}

bool interpretBorderStyle(const std::string_view token, CssBorderStyle& out) {
  if (iequalsAscii(token, "none") || iequalsAscii(token, "hidden")) {
    out = CssBorderStyle::None;
  } else if (iequalsAscii(token, "solid") || iequalsAscii(token, "groove") || iequalsAscii(token, "ridge") ||
             iequalsAscii(token, "inset") || iequalsAscii(token, "outset")) {
    out = CssBorderStyle::Solid;
  } else if (iequalsAscii(token, "double")) {
    out = CssBorderStyle::Double;
  } else if (iequalsAscii(token, "dotted")) {
    out = CssBorderStyle::Dotted;
  } else if (iequalsAscii(token, "dashed")) {
    out = CssBorderStyle::Dashed;
  } else {
    return false;
  }
  return true;
}

// "1px solid #000" -> width and style; colors are ignored (borders draw black).
CssBorderSide interpretBorderShorthand(const std::string_view value) {
  CssBorderSide side;
  bool hasWidth = false;
  forEachDelimitedToken(value, isAsciiWhitespace, [&](const std::string_view token) {
    uint8_t width = 0;
    CssBorderStyle style = CssBorderStyle::None;
    if (interpretBorderWidth(token, width)) {
      side.width = width;
      hasWidth = true;
    } else if (interpretBorderStyle(token, style)) {
      side.style = style;
    }
  });
  if (!hasWidth) side.width = 2;  // medium
  return side;
}

int hexNibble(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  const char lower = asciiToLower(c);
  return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

// Perceived brightness (0-255) of the first color in a background value, or -1.
int colorLuminance(const std::string_view value) {
  const auto luminance = [](const int r, const int g, const int b) { return (r * 299 + g * 587 + b * 114) / 1000; };
  const size_t rgb = value.find("rgb");
  if (rgb != std::string_view::npos) {
    int channels[3] = {};
    int count = 0;
    int current = -1;
    for (size_t i = value.find('(', rgb); i != std::string_view::npos && i < value.size() && count < 3; ++i) {
      if (std::isdigit(static_cast<unsigned char>(value[i]))) {
        current = (current < 0 ? 0 : current * 10) + (value[i] - '0');
      } else if (current >= 0) {
        channels[count++] = value[i] == '%' ? current * 255 / 100 : std::min(current, 255);
        current = -1;
      }
    }
    return count == 3 ? luminance(channels[0], channels[1], channels[2]) : -1;
  }

  int result = -1;
  forEachDelimitedToken(value, isAsciiWhitespace, [&](const std::string_view token) {
    if (result >= 0) return;
    if (token.size() > 1 && token[0] == '#') {
      const std::string_view hex = token.substr(1);
      int c[3] = {-1, -1, -1};
      if (hex.size() == 3 || hex.size() == 4) {
        for (int i = 0; i < 3; ++i) c[i] = hexNibble(hex[i]) * 17;
      } else if (hex.size() == 6 || hex.size() == 8) {
        for (int i = 0; i < 3; ++i) c[i] = hexNibble(hex[2 * i]) * 16 + hexNibble(hex[2 * i + 1]);
      }
      if (c[0] >= 0 && c[1] >= 0 && c[2] >= 0) result = luminance(c[0], c[1], c[2]);
      return;
    }
    struct Named {
      std::string_view name;
      int luminance;
    };
    static constexpr Named NAMED[] = {
        {"white", 255},   {"whitesmoke", 245}, {"gainsboro", 220},   {"lightgray", 211}, {"lightgrey", 211},
        {"silver", 192},  {"darkgray", 169},   {"darkgrey", 169},    {"gray", 128},      {"grey", 128},
        {"dimgray", 105}, {"dimgrey", 105},    {"black", 0},         {"ivory", 254},     {"beige", 243},
        {"linen", 244},   {"lavender", 235},   {"transparent", 255},
    };
    for (const Named& named : NAMED) {
      if (iequalsAscii(token, named.name)) {
        result = named.luminance;
        return;
      }
    }
  });
  return result;
}

// Light backgrounds shade the box; white is invisible on paper, and dark ones
// are skipped because the text inside would stay black.
bool interpretShade(const std::string_view value) {
  const int luminance = colorLuminance(value);
  return luminance >= 128 && luminance < 240;
}

std::string_view stripTrailingImportant(std::string_view value) {
  constexpr std::string_view IMPORTANT = "!important";

  while (!value.empty() && isAsciiWhitespace(value.back())) {
    value.remove_suffix(1);
  }

  if (value.size() < IMPORTANT.size()) {
    return value;
  }

  const size_t suffixPos = value.size() - IMPORTANT.size();
  if (!iequalsAscii(value.substr(suffixPos), IMPORTANT)) {
    return value;
  }

  value.remove_suffix(IMPORTANT.size());
  while (!value.empty() && isAsciiWhitespace(value.back())) {
    value.remove_suffix(1);
  }
  return value;
}

constexpr std::array STYLE_LENGTH_FIELDS = {
    &CssStyle::textIndent,   &CssStyle::marginTop,   &CssStyle::marginBottom,  &CssStyle::marginLeft,
    &CssStyle::marginRight,  &CssStyle::paddingTop,  &CssStyle::paddingBottom, &CssStyle::paddingLeft,
    &CssStyle::paddingRight, &CssStyle::imageHeight, &CssStyle::imageWidth,    &CssStyle::fontSize,
};
constexpr size_t STYLE_LENGTH_FIELD_COUNT = STYLE_LENGTH_FIELDS.size();
constexpr size_t STYLE_WIRE_BYTES =
    5 + STYLE_LENGTH_FIELD_COUNT * (sizeof(decltype(CssLength::value)) + 1) + 6 + 13 + sizeof(uint32_t);
constexpr uint32_t CSS_DEFINED_BITS_MASK = (1u << 31) - 1;
constexpr uint8_t MAX_INITIAL_LETTER = 6;

void encodeStyleWire(const CssStyle& style, uint8_t (&out)[STYLE_WIRE_BYTES]) {
  size_t offset = 0;
  out[offset++] = static_cast<uint8_t>(style.textAlign);
  out[offset++] = static_cast<uint8_t>(style.fontStyle);
  out[offset++] = static_cast<uint8_t>(style.fontWeight);
  out[offset++] = static_cast<uint8_t>(style.textDecoration);
  out[offset++] = static_cast<uint8_t>(style.direction);

  const auto putLength = [&out, &offset](const CssLength& length) {
    memcpy(out + offset, &length.value, sizeof(length.value));
    offset += sizeof(length.value);
    out[offset++] = static_cast<uint8_t>(length.unit);
  };
  for (const auto field : STYLE_LENGTH_FIELDS) {
    putLength(style.*field);
  }
  out[offset++] = static_cast<uint8_t>(style.display);
  out[offset++] = static_cast<uint8_t>(style.verticalAlign);
  out[offset++] = static_cast<uint8_t>(style.listStyleType);
  out[offset++] = style.smallCaps ? 1 : 0;
  out[offset++] = style.pageBreakBefore ? 1 : 0;
  out[offset++] = style.pageBreakAfter ? 1 : 0;
  for (const CssBorderSide* side : {&style.borderTop, &style.borderRight, &style.borderBottom, &style.borderLeft}) {
    out[offset++] = side->width;
    out[offset++] = static_cast<uint8_t>(side->style);
  }
  out[offset++] = style.borderWidthsDefined | (style.borderStylesDefined << 4);
  out[offset++] = style.shaded ? 1 : 0;
  out[offset++] = style.floatLeft ? 1 : 0;
  out[offset++] = style.initialLetter;
  out[offset++] = style.preserveWhitespace ? 1 : 0;

  uint32_t definedBits = 0;
  if (style.defined.textAlign) definedBits |= 1 << 0;
  if (style.defined.fontStyle) definedBits |= 1 << 1;
  if (style.defined.fontWeight) definedBits |= 1 << 2;
  if (style.defined.textDecoration) definedBits |= 1 << 3;
  if (style.defined.textIndent) definedBits |= 1 << 4;
  if (style.defined.marginTop) definedBits |= 1 << 5;
  if (style.defined.marginBottom) definedBits |= 1 << 6;
  if (style.defined.marginLeft) definedBits |= 1 << 7;
  if (style.defined.marginRight) definedBits |= 1 << 8;
  if (style.defined.paddingTop) definedBits |= 1 << 9;
  if (style.defined.paddingBottom) definedBits |= 1 << 10;
  if (style.defined.paddingLeft) definedBits |= 1 << 11;
  if (style.defined.paddingRight) definedBits |= 1 << 12;
  if (style.defined.imageHeight) definedBits |= 1 << 13;
  if (style.defined.imageWidth) definedBits |= 1 << 14;
  if (style.defined.display) definedBits |= 1 << 15;
  if (style.defined.direction) definedBits |= 1 << 16;
  if (style.defined.verticalAlign) definedBits |= 1 << 17;
  if (style.defined.listStyleType) definedBits |= 1 << 18;
  if (style.defined.fontSize) definedBits |= 1 << 19;
  if (style.defined.smallCaps) definedBits |= 1 << 20;
  if (style.defined.pageBreakBefore) definedBits |= 1 << 21;
  if (style.defined.pageBreakAfter) definedBits |= 1 << 22;
  if (style.defined.borderTop) definedBits |= 1 << 23;
  if (style.defined.borderRight) definedBits |= 1 << 24;
  if (style.defined.borderBottom) definedBits |= 1 << 25;
  if (style.defined.borderLeft) definedBits |= 1 << 26;
  if (style.defined.shaded) definedBits |= 1 << 27;
  if (style.defined.floatLeft) definedBits |= 1 << 28;
  if (style.defined.initialLetter) definedBits |= 1 << 29;
  if (style.defined.whiteSpace) definedBits |= 1u << 30;
  memcpy(out + offset, &definedBits, sizeof(definedBits));
}

bool decodeStyleWire(const uint8_t (&in)[STYLE_WIRE_BYTES], CssStyle& style) {
  size_t offset = 0;
  const uint8_t textAlign = in[offset++];
  const uint8_t fontStyle = in[offset++];
  const uint8_t fontWeight = in[offset++];
  const uint8_t textDecoration = in[offset++];
  const uint8_t direction = in[offset++];
  if (textAlign > static_cast<uint8_t>(CssTextAlign::None) || fontStyle > static_cast<uint8_t>(CssFontStyle::Inherit) ||
      fontWeight > static_cast<uint8_t>(CssFontWeight::Inherit) || (textDecoration & ~CSS_TEXT_DECORATION_MASK) != 0 ||
      direction > static_cast<uint8_t>(CssTextDirection::Rtl)) {
    return false;
  }
  style.textAlign = static_cast<CssTextAlign>(textAlign);
  style.fontStyle = static_cast<CssFontStyle>(fontStyle);
  style.fontWeight = static_cast<CssFontWeight>(fontWeight);
  style.textDecoration = static_cast<CssTextDecoration>(textDecoration);
  style.direction = static_cast<CssTextDirection>(direction);

  const auto getLength = [&in, &offset](CssLength& length) {
    decltype(CssLength::value) value = 0;
    memcpy(&value, in + offset, sizeof(value));
    offset += sizeof(length.value);
    const uint8_t unit = in[offset++];
    if (!std::isfinite(value) || unit > static_cast<uint8_t>(CssUnit::Percent)) return false;
    length.value = value;
    length.unit = static_cast<CssUnit>(unit);
    return true;
  };
  for (const auto field : STYLE_LENGTH_FIELDS) {
    if (!getLength(style.*field)) return false;
  }

  const uint8_t display = in[offset++];
  const uint8_t verticalAlign = in[offset++];
  const uint8_t listStyleType = in[offset++];
  if (display > static_cast<uint8_t>(CssDisplay::None) || verticalAlign > static_cast<uint8_t>(CssVerticalAlign::Sub) ||
      listStyleType > static_cast<uint8_t>(CssListStyleType::None)) {
    return false;
  }
  style.display = static_cast<CssDisplay>(display);
  style.verticalAlign = static_cast<CssVerticalAlign>(verticalAlign);
  style.listStyleType = static_cast<CssListStyleType>(listStyleType);

  const uint8_t smallCaps = in[offset++];
  const uint8_t pageBreakBefore = in[offset++];
  const uint8_t pageBreakAfter = in[offset++];
  if (smallCaps > 1 || pageBreakBefore > 1 || pageBreakAfter > 1) return false;
  style.smallCaps = smallCaps != 0;
  style.pageBreakBefore = pageBreakBefore != 0;
  style.pageBreakAfter = pageBreakAfter != 0;

  for (CssBorderSide* side : {&style.borderTop, &style.borderRight, &style.borderBottom, &style.borderLeft}) {
    side->width = in[offset++];
    const uint8_t borderStyle = in[offset++];
    if (borderStyle > static_cast<uint8_t>(CssBorderStyle::Dashed)) return false;
    side->style = static_cast<CssBorderStyle>(borderStyle);
  }
  const uint8_t borderComponents = in[offset++];
  style.borderWidthsDefined = borderComponents & 0x0f;
  style.borderStylesDefined = borderComponents >> 4;
  const uint8_t shaded = in[offset++];
  const uint8_t floatLeft = in[offset++];
  const uint8_t initialLetter = in[offset++];
  if (shaded > 1 || floatLeft > 1 || initialLetter > MAX_INITIAL_LETTER) return false;
  style.shaded = shaded != 0;
  style.floatLeft = floatLeft != 0;
  style.initialLetter = initialLetter;
  const uint8_t preserveWhitespace = in[offset++];
  if (preserveWhitespace > 1) return false;
  style.preserveWhitespace = preserveWhitespace != 0;

  uint32_t definedBits = 0;
  memcpy(&definedBits, in + offset, sizeof(definedBits));
  if ((definedBits & ~CSS_DEFINED_BITS_MASK) != 0) return false;
  style.defined.textAlign = (definedBits & 1 << 0) != 0;
  style.defined.fontStyle = (definedBits & 1 << 1) != 0;
  style.defined.fontWeight = (definedBits & 1 << 2) != 0;
  style.defined.textDecoration = (definedBits & 1 << 3) != 0;
  style.defined.textIndent = (definedBits & 1 << 4) != 0;
  style.defined.marginTop = (definedBits & 1 << 5) != 0;
  style.defined.marginBottom = (definedBits & 1 << 6) != 0;
  style.defined.marginLeft = (definedBits & 1 << 7) != 0;
  style.defined.marginRight = (definedBits & 1 << 8) != 0;
  style.defined.paddingTop = (definedBits & 1 << 9) != 0;
  style.defined.paddingBottom = (definedBits & 1 << 10) != 0;
  style.defined.paddingLeft = (definedBits & 1 << 11) != 0;
  style.defined.paddingRight = (definedBits & 1 << 12) != 0;
  style.defined.imageHeight = (definedBits & 1 << 13) != 0;
  style.defined.imageWidth = (definedBits & 1 << 14) != 0;
  style.defined.display = (definedBits & 1 << 15) != 0;
  style.defined.direction = (definedBits & 1 << 16) != 0;
  style.defined.verticalAlign = (definedBits & 1 << 17) != 0;
  style.defined.listStyleType = (definedBits & 1 << 18) != 0;
  style.defined.fontSize = (definedBits & 1 << 19) != 0;
  style.defined.smallCaps = (definedBits & 1 << 20) != 0;
  style.defined.pageBreakBefore = (definedBits & 1 << 21) != 0;
  style.defined.pageBreakAfter = (definedBits & 1 << 22) != 0;
  style.defined.borderTop = (definedBits & 1 << 23) != 0;
  style.defined.borderRight = (definedBits & 1 << 24) != 0;
  style.defined.borderBottom = (definedBits & 1 << 25) != 0;
  style.defined.borderLeft = (definedBits & 1 << 26) != 0;
  style.defined.shaded = (definedBits & 1 << 27) != 0;
  style.defined.floatLeft = (definedBits & 1 << 28) != 0;
  style.defined.initialLetter = (definedBits & 1 << 29) != 0;
  style.defined.whiteSpace = (definedBits & 1u << 30) != 0;
  return true;
}

}  // anonymous namespace

int CssParser::compareEntryToPieces(const SelectorEntry& entry, const KeyPieces& key, const bool prefixOnly) const {
  const char* stored = selectorPool_.get() + entry.offset;
  size_t index = 0;
  for (uint8_t p = 0; p < key.count; ++p) {
    for (const char c : key.piece[p]) {
      if (index == entry.length) return -1;
      const auto storedByte = static_cast<unsigned char>(stored[index]);
      const auto probeByte = static_cast<unsigned char>(asciiToLower(c));
      if (storedByte != probeByte) return storedByte < probeByte ? -1 : 1;
      ++index;
    }
  }
  return prefixOnly || index == entry.length ? 0 : 1;
}

size_t CssParser::lowerBound(const KeyPieces& key, bool& exact) const {
  size_t low = 0;
  size_t high = entryCount_;
  while (low < high) {
    const size_t middle = low + (high - low) / 2;
    if (compareEntryToPieces(entries_[middle], key) < 0) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  exact = low < entryCount_ && compareEntryToPieces(entries_[low], key) == 0;
  return low;
}

std::string_view CssParser::selectorAt(const size_t index) const {
  const SelectorEntry& entry = entries_[index];
  return {selectorPool_.get() + entry.offset, entry.length};
}

CssParser::PoolResult CssParser::ensureEntryCapacity(const size_t needed) {
  if (needed <= entryCapacity_) return PoolResult::Ready;
  if (needed > MAX_RULES) return PoolResult::Limit;

  size_t capacity = entryCapacity_ ? entryCapacity_ * 2u : 32u;
  while (capacity < needed) capacity *= 2u;
  capacity = std::min(capacity, MAX_RULES);
  auto grown = makeUniqueNoThrow<SelectorEntry[]>(capacity);
  if (!grown) {
    LOG_ERR("CSS", "OOM: selector index (%zu entries)", capacity);
    return PoolResult::OutOfMemory;
  }
  if (entryCount_ > 0) memcpy(grown.get(), entries_.get(), entryCount_ * sizeof(SelectorEntry));
  entries_ = std::move(grown);
  entryCapacity_ = static_cast<uint16_t>(capacity);
  return PoolResult::Ready;
}

CssParser::PoolResult CssParser::ensureSourceOrderCapacity(const size_t needed) {
  if (sourceOrder_ && needed <= sourceOrderCapacity_) return PoolResult::Ready;
  auto grown = makeUniqueNoThrow<uint32_t[]>(needed);
  if (!grown) return PoolResult::OutOfMemory;
  for (size_t i = 0; i < entryCount_; ++i)
    grown[i] = sourceOrder_ ? sourceOrder_[i] : entries_[i].offset;
  if (!sourceOrder_) nextSourceOrder_ = selectorPoolSize_;
  sourceOrder_ = std::move(grown);
  sourceOrderCapacity_ = static_cast<uint16_t>(needed);
  return PoolResult::Ready;
}

CssParser::PoolResult CssParser::ensureSelectorPoolCapacity(const size_t needed) {
  if (needed <= selectorPoolCapacity_) return PoolResult::Ready;
  if (needed > SELECTOR_POOL_CAP) return PoolResult::Limit;

  size_t capacity = selectorPoolCapacity_ ? selectorPoolCapacity_ * 2u : 512u;
  while (capacity < needed) capacity *= 2u;
  capacity = std::min(capacity, SELECTOR_POOL_CAP);
  auto grown = makeUniqueNoThrow<char[]>(capacity);
  if (!grown) {
    LOG_ERR("CSS", "OOM: selector pool (%zu bytes)", capacity);
    return PoolResult::OutOfMemory;
  }
  if (selectorPoolSize_ > 0) memcpy(grown.get(), selectorPool_.get(), selectorPoolSize_);
  selectorPool_ = std::move(grown);
  selectorPoolCapacity_ = static_cast<uint32_t>(capacity);
  return PoolResult::Ready;
}

CssParser::PoolResult CssParser::ensureStyleCapacity(const size_t needed) {
  if (needed <= styleCapacity_) return PoolResult::Ready;
  if (needed > MAX_UNIQUE_STYLES) return PoolResult::Limit;

  size_t capacity = styleCapacity_ ? styleCapacity_ * 2u : 16u;
  while (capacity < needed) capacity *= 2u;
  capacity = std::min(capacity, MAX_UNIQUE_STYLES);
  auto grownStyles = makeUniqueNoThrow<CssStyle[]>(capacity);
  if (!grownStyles) {
    LOG_ERR("CSS", "OOM: style pool (%zu styles)", capacity);
    return PoolResult::OutOfMemory;
  }
  for (size_t i = 0; i < styleCount_; ++i) grownStyles[i] = stylePool_[i];
  stylePool_ = std::move(grownStyles);
  styleCapacity_ = static_cast<uint16_t>(capacity);
  return PoolResult::Ready;
}

CssParser::PoolResult CssParser::internStyle(const CssStyle& style, uint16_t& indexOut) {
  uint8_t wire[STYLE_WIRE_BYTES];
  encodeStyleWire(style, wire);
  for (uint16_t i = 0; i < styleCount_; ++i) {
    const CssStyle& candidate = stylePool_[i];
    if (candidate.defined.fontFamily != style.defined.fontFamily || candidate.fontFamily != style.fontFamily ||
        candidate.fontFamilyChoice != style.fontFamilyChoice) continue;
    // Reject differing length fields before serializing the entire candidate.
    // Compare float representations to preserve the cache wire equality contract.
    bool lengthsEqual = true;
    for (const auto field : STYLE_LENGTH_FIELDS) {
      const CssLength& a = style.*field;
      const CssLength& b = candidate.*field;
      if (a.unit != b.unit || memcmp(&a.value, &b.value, sizeof(a.value)) != 0) {
        lengthsEqual = false;
        break;
      }
    }
    if (!lengthsEqual) continue;
    uint8_t existingWire[STYLE_WIRE_BYTES];
    encodeStyleWire(candidate, existingWire);
    if (memcmp(existingWire, wire, STYLE_WIRE_BYTES) == 0) {
      indexOut = i;
      return PoolResult::Ready;
    }
  }

  const PoolResult capacityResult = ensureStyleCapacity(static_cast<size_t>(styleCount_) + 1);
  if (capacityResult != PoolResult::Ready) return capacityResult;
  stylePool_[styleCount_] = style;
  indexOut = styleCount_++;
  return PoolResult::Ready;
}

void CssParser::noteRuleShape(const std::string_view storedKey) {
  const size_t separator = storedKey.find(CONTEXT_SEPARATOR);
  hasContextualRules_ = hasContextualRules_ || separator != std::string_view::npos;
  const std::string_view subject = storedKey.substr(0, separator);
  hasIdRules_ = hasIdRules_ || subject.find('#') != std::string_view::npos;
  hasCompoundRules_ = hasCompoundRules_ || std::count(subject.begin(), subject.end(), '.') >= 2;
  hasFirstLetterRules_ = hasFirstLetterRules_ || subject.find(':') != std::string_view::npos;
}

void CssParser::findEquivalentRule(const KeyPieces& key, const CssStyle& style, const size_t position,
                                   size_t& latest, size_t& duplicate) const {
  latest = position;
  duplicate = entryCount_;
  uint8_t expected[STYLE_WIRE_BYTES];
  encodeStyleWire(style, expected);
  for (size_t i = position; i < entryCount_ && compareEntryToPieces(entries_[i], key) == 0; ++i) {
    if (sourceOrder_ && sourceOrder_[i] > sourceOrder_[latest]) latest = i;
    if (duplicate != entryCount_) continue;
    const CssStyle& candidate = stylePool_[entries_[i].styleIndex];
    if (candidate.defined.fontFamily != style.defined.fontFamily || candidate.fontFamily != style.fontFamily ||
        candidate.fontFamilyChoice != style.fontFamilyChoice) continue;
    uint8_t actual[STYLE_WIRE_BYTES];
    encodeStyleWire(candidate, actual);
    if (memcmp(expected, actual, STYLE_WIRE_BYTES) == 0) {
      duplicate = i;
      if (!sourceOrder_) break; // The index is newest-first before deferred ordering starts.
    }
  }
}

CssParser::RuleInsertResult CssParser::insertOrMerge(const KeyPieces& key, const CssStyle& style) {
  bool exact = false;
  const size_t position = lowerBound(key, exact);
  size_t latest = position, duplicate = entryCount_;
  const bool wasAdjacent = exact && !sourceOrder_ &&
                           entries_[position].offset + entries_[position].length == selectorPoolSize_;
  if (collectPublisherFonts_ && exact && !wasAdjacent)
    findEquivalentRule(key, style, position, latest, duplicate);

  // Only adjacent rules can merge without moving older declarations past other selectors.
  if (exact && (sourceOrder_ ? sourceOrder_[latest] == nextSourceOrder_ : wasAdjacent)) {
    const uint16_t currentStyleIndex = entries_[latest].styleIndex;
    CssStyle merged = stylePool_[currentStyleIndex];
    merged.applyOver(style);
    bool styleIsShared = false;
    for (uint16_t i = 0; i < entryCount_; ++i) {
      if (i != latest && entries_[i].styleIndex == currentStyleIndex) {
        styleIsShared = true;
        break;
      }
    }
    if (!styleIsShared) {
      stylePool_[currentStyleIndex] = merged;
      return RuleInsertResult::Merged;
    }
    uint16_t styleIndex = 0;
    const PoolResult result = internStyle(merged, styleIndex);
    if (result == PoolResult::Limit) return RuleInsertResult::Limit;
    if (result == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;
    entries_[latest].styleIndex = styleIndex;
    return RuleInsertResult::Merged;
  }

  // An identical later declaration subsumes its earlier copy. The ordinal is
  // updated in place; equal-key entries need not be reordered on each repeat.
  if (duplicate != entryCount_) {
    if (ensureSourceOrderCapacity(entryCapacity_) == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;
    if (nextSourceOrder_ == UINT32_MAX) return RuleInsertResult::Limit;
    sourceOrder_[duplicate] = ++nextSourceOrder_;
    return RuleInsertResult::Merged;
  }

  const PoolResult entryResult = ensureEntryCapacity(static_cast<size_t>(entryCount_) + 1);
  if (entryResult == PoolResult::Limit) return RuleInsertResult::Limit;
  if (entryResult == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;
  if (sourceOrder_) {
    if (ensureSourceOrderCapacity(entryCapacity_) == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;
    if (nextSourceOrder_ == UINT32_MAX) return RuleInsertResult::Limit;
  }

  const size_t requiredSelectorBytes = static_cast<size_t>(selectorPoolSize_) + key.length;
  const PoolResult selectorResult = ensureSelectorPoolCapacity(requiredSelectorBytes);
  if (selectorResult == PoolResult::Limit) return RuleInsertResult::Limit;
  if (selectorResult == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;

  uint16_t styleIndex = 0;
  const PoolResult styleResult = internStyle(style, styleIndex);
  if (styleResult == PoolResult::Limit) return RuleInsertResult::Limit;
  if (styleResult == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;

  const uint32_t selectorOffset = selectorPoolSize_;
  char* destination = selectorPool_.get() + selectorOffset;
  for (uint8_t p = 0; p < key.count; ++p) {
    for (const char c : key.piece[p]) *destination++ = asciiToLower(c);
  }
  selectorPoolSize_ = static_cast<uint32_t>(requiredSelectorBytes);

  SelectorEntry* entries = entries_.get();
  memmove(entries + position + 1, entries + position, (entryCount_ - position) * sizeof(SelectorEntry));
  if (sourceOrder_) {
    memmove(sourceOrder_.get() + position + 1, sourceOrder_.get() + position,
            (entryCount_ - position) * sizeof(uint32_t));
    sourceOrder_[position] = ++nextSourceOrder_;
  }
  entries[position] = {selectorOffset, styleIndex, static_cast<uint16_t>(key.length)};
  ++entryCount_;
  noteRuleShape(selectorAt(position));
  return RuleInsertResult::Inserted;
}

// Property value interpreters

CssTextAlign CssParser::interpretAlignment(std::string_view val) {
  val = trimAsciiWhitespace(val);

  if (iequalsAscii(val, "left") || iequalsAscii(val, "start")) return CssTextAlign::Left;
  if (iequalsAscii(val, "right") || iequalsAscii(val, "end")) return CssTextAlign::Right;
  if (iequalsAscii(val, "center")) return CssTextAlign::Center;
  if (iequalsAscii(val, "justify")) return CssTextAlign::Justify;

  return CssTextAlign::Left;
}

CssFontStyle CssParser::interpretFontStyle(std::string_view val) {
  val = trimAsciiWhitespace(val);

  if (iequalsAscii(val, "inherit")) return CssFontStyle::Inherit;
  if (iequalsAscii(val, "italic") || iequalsAscii(val, "oblique")) return CssFontStyle::Italic;
  return CssFontStyle::Normal;
}

CssFontWeight CssParser::interpretFontWeight(std::string_view val) {
  val = trimAsciiWhitespace(val);

  if (iequalsAscii(val, "inherit")) return CssFontWeight::Inherit;
  // Named values
  if (iequalsAscii(val, "bold") || iequalsAscii(val, "bolder")) return CssFontWeight::Bold;
  if (iequalsAscii(val, "normal") || iequalsAscii(val, "lighter")) return CssFontWeight::Normal;

  // Numeric values: 100-900
  // CSS spec: 400 = normal, 700 = bold
  // We use: 0-400 = normal, 700+ = bold, 500-600 = normal (conservative)
  long numericWeight = 0;
  if (tryParseNumber(val, numericWeight)) {
    return numericWeight >= 700 ? CssFontWeight::Bold : CssFontWeight::Normal;
  }
  return CssFontWeight::Normal;
}

CssTextDecoration CssParser::interpretDecoration(std::string_view val) {
  // text-decoration can have multiple space-separated values. Compare whole tokens
  // so malformed values like "notunderline" do not accidentally enable a line.
  CssTextDecoration result = CssTextDecoration::None;
  bool explicitNone = false;
  forEachDelimitedToken(val, isAsciiWhitespace, [&](const std::string_view token) {
    if (iequalsAscii(token, "none")) {
      explicitNone = true;
    } else if (iequalsAscii(token, "underline")) {
      result = result | CssTextDecoration::Underline;
    } else if (iequalsAscii(token, "line-through")) {
      result = result | CssTextDecoration::LineThrough;
    }
  });
  return explicitNone ? CssTextDecoration::None : result;
}

CssLength CssParser::interpretLength(std::string_view val) {
  CssLength result;
  tryInterpretLength(val, result);
  return result;
}

bool CssParser::tryInterpretLength(std::string_view val, CssLength& out) {
  val = trimAsciiWhitespace(val);
  if (val.empty()) {
    out = CssLength{};
    return false;
  }

  size_t unitStart = val.size();
  for (size_t i = 0; i < val.size(); ++i) {
    const char c = val[i];
    if (!std::isdigit(c) && c != '.' && c != '-' && c != '+') {
      unitStart = i;
      break;
    }
  }

  float numericValue;
  if (!tryParseNumber(val.substr(0, unitStart), numericValue)) {
    out = CssLength{};
    return false;  // No number parsed (e.g. auto, inherit, initial)
  }

  const std::string_view unitPart = val.substr(unitStart);
  auto unit = CssUnit::Pixels;
  if (iequalsAscii(unitPart, "em")) {
    unit = CssUnit::Em;
  } else if (iequalsAscii(unitPart, "rem")) {
    unit = CssUnit::Rem;
  } else if (iequalsAscii(unitPart, "pt")) {
    unit = CssUnit::Points;
  } else if (unitPart == "%") {
    unit = CssUnit::Percent;
  }

  out = CssLength{numericValue, unit};
  return true;
}

bool CssParser::tryInterpretFontSize(std::string_view val, CssLength& out) {
  val = trimAsciiWhitespace(val);

  struct Keyword {
    std::string_view name;
    float scale;
    CssUnit unit;
  };
  static constexpr Keyword KEYWORDS[] = {
      {"xx-small", 0.6f, CssUnit::Rem}, {"x-small", 0.75f, CssUnit::Rem},  {"small", 0.89f, CssUnit::Rem},
      {"medium", 1.0f, CssUnit::Rem},   {"large", 1.2f, CssUnit::Rem},     {"x-large", 1.5f, CssUnit::Rem},
      {"xx-large", 2.0f, CssUnit::Rem}, {"xxx-large", 3.0f, CssUnit::Rem}, {"smaller", 0.83f, CssUnit::Em},
      {"larger", 1.2f, CssUnit::Em},
  };
  for (const Keyword& keyword : KEYWORDS) {
    if (iequalsAscii(val, keyword.name)) {
      out = CssLength{keyword.scale, keyword.unit};
      return true;
    }
  }

  size_t unitStart = val.size();
  for (size_t i = 0; i < val.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(val[i])) && val[i] != '.' && val[i] != '+' && val[i] != '-') {
      unitStart = i;
      break;
    }
  }
  float number = 0;
  if (!tryParseNumber(val.substr(0, unitStart), number) || !(number > 0)) return false;

  // Absolute sizes resolve against the CSS default body size: 16px = 12pt = 1rem.
  const std::string_view unit = val.substr(unitStart);
  if (unit.empty() || iequalsAscii(unit, "px")) {
    out = CssLength{number / 16.0f, CssUnit::Rem};
  } else if (iequalsAscii(unit, "pt")) {
    out = CssLength{number / 12.0f, CssUnit::Rem};
  } else if (iequalsAscii(unit, "rem")) {
    out = CssLength{number, CssUnit::Rem};
  } else if (iequalsAscii(unit, "em")) {
    out = CssLength{number, CssUnit::Em};
  } else if (unit == "%") {
    out = CssLength{number / 100.0f, CssUnit::Em};
  } else if (iequalsAscii(unit, "ex") || iequalsAscii(unit, "ch")) {
    out = CssLength{number / 2.0f, CssUnit::Em};
  } else {
    return false;
  }
  return true;
}

// Declaration parsing

void CssParser::parseDeclarationIntoStyle(std::string_view decl, CssStyle& style) {
  const size_t colonPos = decl.find(':');
  if (colonPos == std::string_view::npos || colonPos == 0) return;

  const std::string_view name = trimAsciiWhitespace(decl.substr(0, colonPos));
  std::string_view value = trimAsciiWhitespace(decl.substr(colonPos + 1));

  if (name.empty() || value.empty()) return;

  value = stripTrailingImportant(value);

  if (iequalsAscii(name, "white-space")) {
    const bool preserve =
        iequalsAscii(value, "pre-wrap") || iequalsAscii(value, "pre") || iequalsAscii(value, "break-spaces");
    if (preserve || iequalsAscii(value, "normal")) {
      style.preserveWhitespace = preserve;
      style.defined.whiteSpace = 1;
    }
  } else if (iequalsAscii(name, "text-align")) {
    style.textAlign = interpretAlignment(value);
    style.defined.textAlign = 1;
  } else if (iequalsAscii(name, "font-style")) {
    style.fontStyle = interpretFontStyle(value);
    style.defined.fontStyle = 1;
  } else if (iequalsAscii(name, "font-weight")) {
    style.fontWeight = interpretFontWeight(value);
    style.defined.fontWeight = 1;
  } else if (iequalsAscii(name, "text-decoration") || iequalsAscii(name, "text-decoration-line")) {
    style.textDecoration = interpretDecoration(value);
    style.defined.textDecoration = 1;
  } else if (iequalsAscii(name, "text-indent")) {
    style.textIndent = interpretLength(value);
    style.defined.textIndent = 1;
  } else if (iequalsAscii(name, "margin-top")) {
    style.marginTop = interpretLength(value);
    style.defined.marginTop = 1;
  } else if (iequalsAscii(name, "margin-bottom")) {
    style.marginBottom = interpretLength(value);
    style.defined.marginBottom = 1;
  } else if (iequalsAscii(name, "margin-left")) {
    style.marginLeft = interpretLength(value);
    style.defined.marginLeft = 1;
  } else if (iequalsAscii(name, "margin-right")) {
    style.marginRight = interpretLength(value);
    style.defined.marginRight = 1;
  } else if (iequalsAscii(name, "margin")) {
    std::string_view margins[4];
    const size_t count = collectEdgeValueTokens(value, margins);
    if (count > 0) {
      style.marginTop = interpretLength(margins[0]);
      style.marginRight = count >= 2 ? interpretLength(margins[1]) : style.marginTop;
      style.marginBottom = count >= 3 ? interpretLength(margins[2]) : style.marginTop;
      style.marginLeft = count >= 4 ? interpretLength(margins[3]) : style.marginRight;
      style.defined.marginTop = style.defined.marginRight = style.defined.marginBottom = style.defined.marginLeft = 1;
    }
  } else if (iequalsAscii(name, "padding-top")) {
    style.paddingTop = interpretLength(value);
    style.defined.paddingTop = 1;
  } else if (iequalsAscii(name, "padding-bottom")) {
    style.paddingBottom = interpretLength(value);
    style.defined.paddingBottom = 1;
  } else if (iequalsAscii(name, "padding-left")) {
    style.paddingLeft = interpretLength(value);
    style.defined.paddingLeft = 1;
  } else if (iequalsAscii(name, "padding-right")) {
    style.paddingRight = interpretLength(value);
    style.defined.paddingRight = 1;
  } else if (iequalsAscii(name, "padding")) {
    std::string_view paddings[4];
    const size_t count = collectEdgeValueTokens(value, paddings);
    if (count > 0) {
      style.paddingTop = interpretLength(paddings[0]);
      style.paddingRight = count >= 2 ? interpretLength(paddings[1]) : style.paddingTop;
      style.paddingBottom = count >= 3 ? interpretLength(paddings[2]) : style.paddingTop;
      style.paddingLeft = count >= 4 ? interpretLength(paddings[3]) : style.paddingRight;
      style.defined.paddingTop = style.defined.paddingRight = style.defined.paddingBottom = style.defined.paddingLeft =
          1;
    }
  } else if (iequalsAscii(name, "height")) {
    CssLength len;
    if (tryInterpretLength(value, len)) {
      style.imageHeight = len;
      style.defined.imageHeight = 1;
    }
  } else if (iequalsAscii(name, "width")) {
    CssLength len;
    if (tryInterpretLength(value, len)) {
      style.imageWidth = len;
      style.defined.imageWidth = 1;
    }
  } else if (iequalsAscii(name, "display")) {
    style.display = iequalsAscii(value, "none") ? CssDisplay::None : CssDisplay::Block;
    style.defined.display = 1;
  } else if (iequalsAscii(name, "direction")) {
    if (iequalsAscii(value, "rtl")) {
      style.direction = CssTextDirection::Rtl;
      style.defined.direction = 1;
    } else if (iequalsAscii(value, "ltr")) {
      style.direction = CssTextDirection::Ltr;
      style.defined.direction = 1;
    }
  } else if (iequalsAscii(name, "vertical-align")) {
    if (iequalsAscii(value, "super")) {
      style.verticalAlign = CssVerticalAlign::Super;
      style.defined.verticalAlign = 1;
    } else if (iequalsAscii(value, "sub")) {
      style.verticalAlign = CssVerticalAlign::Sub;
      style.defined.verticalAlign = 1;
    }
  } else if (iequalsAscii(name, "font-size")) {
    CssLength size;
    if (tryInterpretFontSize(value, size)) {
      style.fontSize = size;
      style.defined.fontSize = 1;
    }
  } else if (iequalsAscii(name, "font-variant") || iequalsAscii(name, "font-variant-caps")) {
    bool smallCaps = false;
    forEachDelimitedToken(value, isAsciiWhitespace, [&](const std::string_view token) {
      smallCaps = smallCaps || iequalsAscii(token, "small-caps") || iequalsAscii(token, "all-small-caps");
    });
    style.smallCaps = smallCaps;
    style.defined.smallCaps = 1;
  } else if (iequalsAscii(name, "page-break-before") || iequalsAscii(name, "break-before")) {
    style.pageBreakBefore = interpretForcedBreak(value);
    style.defined.pageBreakBefore = 1;
  } else if (iequalsAscii(name, "page-break-after") || iequalsAscii(name, "break-after")) {
    style.pageBreakAfter = interpretForcedBreak(value);
    style.defined.pageBreakAfter = 1;
  } else if (name.size() >= 6 && iequalsAscii(name.substr(0, 6), "border")) {
    parseBorderDeclaration(name, value, style);
  } else if (iequalsAscii(name, "background-color") || iequalsAscii(name, "background")) {
    style.shaded = interpretShade(value);
    style.defined.shaded = 1;
  } else if (iequalsAscii(name, "float")) {
    style.floatLeft = iequalsAscii(value, "left");
    style.defined.floatLeft = 1;
  } else if (iequalsAscii(name, "initial-letter")) {
    uint32_t lines = 0;
    forEachDelimitedToken(value, isAsciiWhitespace, [&](const std::string_view token) {
      float number = 0;
      if (lines == 0 && tryParseNumber(token, number) && number >= 1) lines = static_cast<uint32_t>(number + 0.5f);
    });
    style.initialLetter = static_cast<uint8_t>(std::min<uint32_t>(lines, MAX_INITIAL_LETTER));
    style.defined.initialLetter = 1;
  } else if (iequalsAscii(name, "list-style-type")) {
    const std::string_view listStyleValue = stripTrailingImportant(value);
    style.listStyleType = iequalsAscii(listStyleValue, "none") ? CssListStyleType::None : CssListStyleType::Disc;
    style.defined.listStyleType = 1;
  }
}

void CssParser::parseBorderDeclaration(const std::string_view name, const std::string_view value, CssStyle& style) {
  CssBorderSide* sides[4] = {&style.borderTop, &style.borderRight, &style.borderBottom, &style.borderLeft};
  const auto markDefined = [&style](const size_t side, const bool width, const bool borderStyle) {
    if (width) style.borderWidthsDefined |= 1u << side;
    if (borderStyle) style.borderStylesDefined |= 1u << side;
    if (side == 0) style.defined.borderTop = 1;
    if (side == 1) style.defined.borderRight = 1;
    if (side == 2) style.defined.borderBottom = 1;
    if (side == 3) style.defined.borderLeft = 1;
  };
  static constexpr std::string_view SIDE_NAMES[] = {"top", "right", "bottom", "left"};

  if (iequalsAscii(name, "border")) {
    const CssBorderSide side = interpretBorderShorthand(value);
    for (size_t i = 0; i < 4; ++i) {
      *sides[i] = side;
      markDefined(i, true, true);
    }
    return;
  }

  // border-width / border-style take 1-4 edge values (top, right, bottom, left).
  const bool edgeWidths = iequalsAscii(name, "border-width");
  if (edgeWidths || iequalsAscii(name, "border-style")) {
    std::string_view tokens[4];
    const size_t count = collectEdgeValueTokens(value, tokens);
    if (count == 0) return;
    const size_t source[4] = {0, count >= 2 ? 1u : 0u, count >= 3 ? 2u : 0u, count >= 4 ? 3u : (count >= 2 ? 1u : 0u)};
    for (size_t i = 0; i < 4; ++i) {
      const std::string_view token = tokens[source[i]];
      if (edgeWidths ? interpretBorderWidth(token, sides[i]->width) : interpretBorderStyle(token, sides[i]->style)) {
        markDefined(i, edgeWidths, !edgeWidths);
      }
    }
    return;
  }

  // border-<side>, border-<side>-width, border-<side>-style
  if (name.size() <= 7 || name[6] != '-') return;
  const std::string_view prefix = name.substr(7);  // after "border-"
  for (size_t i = 0; i < 4; ++i) {
    if (prefix.size() < SIDE_NAMES[i].size() || !iequalsAscii(prefix.substr(0, SIDE_NAMES[i].size()), SIDE_NAMES[i])) {
      continue;
    }
    const std::string_view suffix = prefix.substr(SIDE_NAMES[i].size());
    if (suffix.empty()) {
      *sides[i] = interpretBorderShorthand(value);
      markDefined(i, true, true);
    } else if (iequalsAscii(suffix, "-width")) {
      if (interpretBorderWidth(trimAsciiWhitespace(value), sides[i]->width)) markDefined(i, true, false);
    } else if (iequalsAscii(suffix, "-style")) {
      if (interpretBorderStyle(trimAsciiWhitespace(value), sides[i]->style)) markDefined(i, false, true);
    }
    return;
  }
}

CssStyle CssParser::parseDeclarations(std::string_view declBlock) {
  CssStyle style;

  size_t start = 0;
  for (size_t i = 0; i <= declBlock.size(); ++i) {
    if (i == declBlock.size() || declBlock[i] == ';') {
      if (i > start) {
        parseDeclarationIntoStyle(declBlock.substr(start, i - start), style);
      }
      start = i + 1;
    }
  }

  return style;
}

// Rule processing

void CssParser::processRuleBlockWithStyle(std::string_view selectorGroup, const CssStyle& style) {
  // Skip rules that don't define any supported properties to save RAM.
  if (!style.defined.anySet()) {
    return;
  }

  // Walk comma-separated selectors in place. The bounded store reports every
  // capacity or allocation failure without crossing a throwing STL boundary.
  forEachDelimitedToken(
      selectorGroup, [](char c) { return c == ','; },
      [&](std::string_view sel) {
        if (sel.size() > MAX_SELECTOR_LENGTH) {
          LOG_DBG("CSS", "Selector too long (%zu > %zu), skipping", sel.size(), MAX_SELECTOR_LENGTH);
          return;
        }

        // ::first-letter (or legacy :first-letter) rules are stored under their own key.
        bool firstLetter = false;
        for (const std::string_view suffix : {FIRST_LETTER_MARKER, FIRST_LETTER_MARKER.substr(1)}) {
          if (!firstLetter && sel.size() > suffix.size() &&
              iequalsAscii(sel.substr(sel.size() - suffix.size()), suffix)) {
            sel.remove_suffix(suffix.size());
            firstLetter = true;
          }
        }

        // Sibling combinators, attribute selectors and other pseudo-classes/elements are unsupported.
        constexpr std::string_view kUnsupportedSelectorChars = "+~[:";
        if (sel.find_first_of(kUnsupportedSelectorChars) != std::string_view::npos) return;

        std::string_view context = sel;
        CompoundSelector subject;
        if (!parseCompound(popTrailingCompound(context), subject) || subject.empty()) return;
        bool hasAncestor = false;
        for (std::string_view rest = context;;) {
          popTrailingCombinator(rest);
          if (rest.empty()) break;
          CompoundSelector ancestor;
          if (!parseCompound(popTrailingCompound(rest), ancestor)) return;
          hasAncestor = true;
        }
        if (!context.empty() && !hasAncestor) return;

        // Canonical subject: element, #id, then classes in sorted order, which is
        // the order resolveStyle enumerates them in.
        sortIgnoringAsciiCase(subject.classes, subject.classCount);
        KeyPieces key;
        key.add(subject.tag);
        if (!subject.id.empty()) {
          key.add(ID_MARKER);
          key.add(subject.id);
        }
        for (uint8_t i = 0; i < subject.classCount; ++i) {
          key.add(CLASS_MARKER);
          key.add(subject.classes[i]);
        }
        if (firstLetter) key.add(FIRST_LETTER_MARKER);
        if (hasAncestor) {
          key.add(CONTEXT_SEPARATOR);
          key.add(context);
        }

        if (ruleGrowthStopped_) {
          // Continue the cascade for stored selectors without retrying failed
          // allocations for new rules.
          bool exact = false;
          const size_t matchingIndex = lowerBound(key, exact);
          if (!exact || matchingIndex >= entryCount_) return;
        }
        const RuleInsertResult result = insertOrMerge(key, style);
        if (result == RuleInsertResult::Limit) {
          LOG_ERR("CSS", "CSS rule store limit reached at %u rules", entryCount_);
          ruleGrowthStopped_ = true;
        } else if (result == RuleInsertResult::OutOfMemory) {
          LOG_ERR("CSS", "OOM while growing CSS rule store at %u rules", entryCount_);
          ruleGrowthStopped_ = true;
        }
      });
}

// Main parsing entry point

CssParser::ParseResult CssParser::loadFromStream(HalFile& source, const std::string_view baseDir) {
  if (!source) {
    if (collectPublisherFonts_) publisherCollectionIncomplete_ = true;
    return ParseResult::Error;
  }
  return loadFromChunks(
      [](void* context, ChunkConsumer consume, void* consumerContext) {
        auto& file = *static_cast<HalFile*>(context);
        uint8_t buffer[READ_BUFFER_SIZE];
        while (file.available()) {
          const int count = file.read(buffer, sizeof(buffer));
          if (count <= 0 || !consume(consumerContext, buffer, static_cast<size_t>(count))) return false;
        }
        return true;
      },
      &source, baseDir);
}

CssParser::ParseResult CssParser::loadFromChunks(ChunkProducer producer, void* producerContext,
                                                 const std::string_view baseDir) {
  if (!producer) {
    if (collectPublisherFonts_) publisherCollectionIncomplete_ = true;
    return ParseResult::Error;
  }
  // ZIP inflation now overlaps parsing. Keep these fixed buffers off the
  // nested inflater stack; their bounded allocation exists only for parsing.
  struct Scratch {
    StackBuffer selector;
    StackBuffer declarations;
  };
  auto scratch = makeUniqueNoThrow<Scratch>();
  if (!scratch) {
    if (collectPublisherFonts_) publisherCollectionIncomplete_ = true;
    return ParseResult::Error;
  }
  auto& selector = scratch->selector;
  auto& declBuffer = scratch->declarations;
  size_t totalRead = 0;

  bool inComment = false;
  bool maybeSlash = false;
  bool prevStar = false;

  bool inAtRule = false;
  int atDepth = 0;
  char atKeyword[16]{};
  size_t atKeywordLen = 0;
  bool atKeywordDone = false;
  bool inFontFace = false;
  char faceQuote = 0;
  bool faceEscape = false;
  char cssQuote = 0;
  bool cssEscape = false;

  int bodyDepth = 0;
  bool skippingRule = false;
  bool selectorTruncated = false;
  bool declarationTruncated = false;
  bool inputTruncated = false;
  CssStyle currentStyle;

  auto handleChar = [&](const char c, bool quoted = false, bool escaped = false) {
    if (inAtRule) {
      if (!collectPublisherFonts_) {
        if (c == '{')
          ++atDepth;
        else if (c == '}') {
          if (atDepth > 0) --atDepth;
          if (atDepth == 0) inAtRule = false;
        } else if (c == ';' && atDepth == 0)
          inAtRule = false;
        return;
      }
      if (escaped && inFontFace && atDepth == 1) {
        if (!declBuffer.push_back(c)) { declarationTruncated = true; inputTruncated = true; }
        return;
      }
      if (inFontFace && atDepth == 1 && (faceQuote || c == '\"' || c == '\'')) {
        if (!declBuffer.push_back(c)) { declarationTruncated = true; inputTruncated = true; }
        if (faceEscape) faceEscape = false;
        else if (faceQuote && c == '\\') faceEscape = true;
        else if (faceQuote && c == faceQuote) faceQuote = 0;
        else if (!faceQuote) faceQuote = c;
        return;
      }
      if (c == '{') {
        ++atDepth;
        if (collectPublisherFonts_ && atDepth == 1 && std::string_view(atKeyword, atKeywordLen) == "font-face") {
          inFontFace = true;
          faceQuote = 0;
          faceEscape = false;
          declBuffer.clear();
          declarationTruncated = false;
        }
      } else if (c == '}') {
        if (atDepth > 0) --atDepth;
        if (atDepth == 0) {
          if (inFontFace && !declarationTruncated) parsePublisherFace(declBuffer, baseDir);
          inFontFace = false;
          declBuffer.clear();
          declarationTruncated = false;
          inAtRule = false;
        }
      } else if (c == ';' && atDepth == 0) {
        inAtRule = false;
      } else if (atDepth == 0 && !atKeywordDone) {
        if (isIdentChar(c) && atKeywordLen < sizeof(atKeyword))
          atKeyword[atKeywordLen++] = asciiToLower(c);
        else
          atKeywordDone = true;
      } else if (inFontFace && atDepth == 1 && !declBuffer.push_back(c)) {
        declarationTruncated = true;
        inputTruncated = true;
      }
      return;
    }

    // Quoted declaration values may contain CSS delimiters. Keep every
    // byte in the current token rather than changing rule nesting or ending
    // a declaration; quote/escape state is maintained by handleBytes.
    if (collectPublisherFonts_ && quoted) {
      if (bodyDepth == 0) {
        if (!selector.push_back(c)) { selectorTruncated = true; inputTruncated = true; }
      } else if (bodyDepth == 1 && !skippingRule && !declBuffer.push_back(c)) {
        declarationTruncated = true;
        inputTruncated = true;
      }
      return;
    }

    if (bodyDepth == 0) {
      if (selector.empty() && isAsciiWhitespace(c)) {
        return;
      }
      if (c == '@' && selector.empty()) {
        inAtRule = true;
        atDepth = 0;
        atKeywordLen = 0;
        atKeywordDone = false;
        return;
      }
      if (c == '{') {
        bodyDepth = 1;
        currentStyle = CssStyle{};
        declBuffer.clear();
        skippingRule = selectorTruncated || selector.size() > MAX_SELECTOR_LENGTH * 4;
        return;
      }
      if (!selector.push_back(c)) {
        selectorTruncated = true;
        inputTruncated = true;
      }
      return;
    }

    // bodyDepth > 0
    if (c == '{') {
      ++bodyDepth;
      return;
    }
    if (c == '}') {
      --bodyDepth;
      if (bodyDepth == 0) {
        if (!skippingRule && !declarationTruncated && !declBuffer.empty()) {
          parseDeclarationIntoStyle(declBuffer, currentStyle);
          if (collectPublisherFonts_) parsePublisherDeclaration(declBuffer, currentStyle);
        }
        if (!skippingRule) {
          processRuleBlockWithStyle(selector, currentStyle);
        }
        selector.clear();
        declBuffer.clear();
        skippingRule = false;
        selectorTruncated = false;
        declarationTruncated = false;
        return;
      }
      return;
    }
    if (bodyDepth > 1) {
      return;
    }
    if (!skippingRule) {
      if (c == ';') {
        if (!declarationTruncated && !declBuffer.empty()) {
          parseDeclarationIntoStyle(declBuffer, currentStyle);
          if (collectPublisherFonts_) parsePublisherDeclaration(declBuffer, currentStyle);
        }
        declBuffer.clear();
        declarationTruncated = false;
      } else {
        if (!declBuffer.push_back(c)) {
          declarationTruncated = true;
          inputTruncated = true;
        }
      }
    }
  };

  auto handleBytes = [&](const uint8_t* buffer, size_t size) {
    totalRead += size;
    for (size_t i = 0; i < size; ++i) {
      const char c = static_cast<char>(buffer[i]);
      if (collectPublisherFonts_ && cssQuote) {
        handleChar(c, true);
        if (cssEscape) cssEscape = false;
        else if (c == '\\') cssEscape = true;
        else if (c == cssQuote) cssQuote = 0;
        continue;
      }
      if (collectPublisherFonts_ && cssEscape) {
        handleChar(c, true, true);
        cssEscape = false;
        continue;
      }
      if (inComment) {
        if (prevStar && c == '/') {
          inComment = false;
          prevStar = false;
          continue;
        }
        prevStar = c == '*';
        continue;
      }
      if (maybeSlash) {
        if (c == '*') {
          inComment = true;
          maybeSlash = false;
          prevStar = false;
          continue;
        }
        handleChar('/');
        maybeSlash = false;
      }
      if (c == '/') {
        maybeSlash = true;
        continue;
      }
      if (collectPublisherFonts_ && c == '\\') {
        handleChar(c, true, true);
        cssEscape = true;
        continue;
      }
      const bool openingQuote = collectPublisherFonts_ && (c == '\"' || c == '\'');
      if (openingQuote) cssQuote = c;
      handleChar(c, openingQuote);
    }
  };
  using Handler = decltype(handleBytes);
  if (!producer(producerContext, [](void* context, const uint8_t* bytes, size_t size) {
        if (size && !bytes) return false;
        (*static_cast<Handler*>(context))(bytes, size);
        return true;
      }, &handleBytes)) {
    if (collectPublisherFonts_) publisherCollectionIncomplete_ = true;
    return ParseResult::Error;
  }

  if (maybeSlash) {
    handleChar('/');
  }

  if (inputTruncated) {
    LOG_ERR("CSS", "CSS input exceeded parser buffer; cache will remain partial");
  }
  const bool incompleteInput = bodyDepth > 0 || inAtRule || inComment || cssQuote || cssEscape || !selector.empty();
  LOG_DBG("CSS", "Parsed %zu rules from %zu bytes", ruleCount(), totalRead);
  const bool incomplete = ruleGrowthStopped_ || inputTruncated || incompleteInput;
  if (collectPublisherFonts_ && incomplete) publisherCollectionIncomplete_ = true;
  return incomplete ? ParseResult::Partial : ParseResult::Complete;
}

namespace {
std::string_view publisherUnquote(std::string_view value) {
  value = trimAsciiWhitespace(value);
  if (value.size() >= 2 && (value.front() == '\"' || value.front() == '\'') && value.back() == value.front())
    value = value.substr(1, value.size() - 2);
  return value;
}

// Normalize one CSS family token into bounded UTF-8. Quoted spaces remain
// exact; unquoted whitespace separates identifiers and is collapsed.
bool normalizePublisherFamily(std::string_view raw, char* output, size_t& length, bool& quoted) {
  raw = trimAsciiWhitespace(raw);
  quoted = raw.size() >= 2 && (raw.front() == '\"' || raw.front() == '\'') && raw.back() == raw.front();
  if (quoted) raw = raw.substr(1, raw.size() - 2);
  else if (!raw.empty() && (raw.front() == '\"' || raw.front() == '\'')) return false;
  length = 0;
  bool pendingSpace = false;
  const auto append = [&](uint32_t cp) {
    if (!cp || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
    uint8_t bytes[4];
    size_t count = 0;
    if (cp < 0x80) bytes[count++] = static_cast<uint8_t>(cp);
    else if (cp < 0x800) {
      bytes[count++] = 0xc0 | (cp >> 6); bytes[count++] = 0x80 | (cp & 0x3f);
    } else if (cp < 0x10000) {
      bytes[count++] = 0xe0 | (cp >> 12); bytes[count++] = 0x80 | ((cp >> 6) & 0x3f); bytes[count++] = 0x80 | (cp & 0x3f);
    } else {
      bytes[count++] = 0xf0 | (cp >> 18); bytes[count++] = 0x80 | ((cp >> 12) & 0x3f);
      bytes[count++] = 0x80 | ((cp >> 6) & 0x3f); bytes[count++] = 0x80 | (cp & 0x3f);
    }
    if (pendingSpace && length) {
      if (length == PublisherFontTable::MAX_NAME) return false;
      output[length++] = ' ';
    }
    pendingSpace = false;
    if (count > PublisherFontTable::MAX_NAME - length) return false;
    for (size_t j = 0; j < count; ++j) output[length++] = static_cast<char>(bytes[j]);
    return true;
  };
  for (size_t i = 0; i < raw.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(raw[i]);
    if (c == '\\') {
      if (++i == raw.size()) return false;
      if (raw[i] == '\n' || raw[i] == '\r' || raw[i] == '\f') {
        if (raw[i] == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
        continue;
      }
      auto hexValue = [](char h) -> int {
        if (h >= '0' && h <= '9') return h - '0';
        if (h >= 'a' && h <= 'f') return h - 'a' + 10;
        if (h >= 'A' && h <= 'F') return h - 'A' + 10;
        return -1;
      };
      int digit = hexValue(raw[i]);
      if (digit < 0) {
        // A non-ASCII escaped character requires decoding a full UTF-8 scalar.
        // Refuse the unsupported form rather than corrupting its identity.
        if (static_cast<unsigned char>(raw[i]) >= 0x80) return false;
        if (!append(static_cast<unsigned char>(raw[i]))) return false;
        continue;
      }
      uint32_t cp = 0;
      unsigned digits = 0;
      do {
        cp = (cp << 4) | static_cast<uint32_t>(digit);
        ++digits;
        if (digits == 6 || i + 1 == raw.size() || (digit = hexValue(raw[i + 1])) < 0) break;
        ++i;
      } while (true);
      if (i + 1 < raw.size() && isAsciiWhitespace(raw[i + 1])) {
        ++i;
        if (raw[i] == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
      }
      if (!append(cp)) return false;
    } else if (!quoted && isAsciiWhitespace(c)) {
      pendingSpace = true;
    } else {
      if (!quoted && c == ',') return false;
      // Preserve non-ASCII UTF-8 bytes verbatim; full Unicode case folding is
      // deliberately not approximated by the family table.
      if (pendingSpace && length) {
        if (length == PublisherFontTable::MAX_NAME) return false;
        output[length++] = ' ';
      }
      pendingSpace = false;
      if (length == PublisherFontTable::MAX_NAME) return false;
      output[length++] = static_cast<char>(c);
    }
  }
  return length != 0;
}

template <typename Callback>
bool forEachPublisherFamily(std::string_view value, Callback callback) {
  size_t start = 0;
  char quote = 0;
  bool escaped = false;
  for (size_t i = 0; i <= value.size(); ++i) {
    if (i < value.size()) {
      const char c = value[i];
      if (escaped) { escaped = false; continue; }
      if (c == '\\') { escaped = true; continue; }
      if (quote) { if (c == quote) quote = 0; continue; }
      if (c == '\"' || c == '\'') { quote = c; continue; }
      if (c != ',') continue;
    } else if (quote || escaped) return false;
    char name[PublisherFontTable::MAX_NAME];
    size_t length = 0;
    bool quoted = false;
    if (!normalizePublisherFamily(value.substr(start, i - start), name, length, quoted) ||
        !callback(std::string_view(name, length), quoted, i == value.size())) return false;
    start = i + 1;
  }
  return true;
}

bool isPublisherGeneric(std::string_view name) {
  constexpr std::string_view generic[] = {"serif", "sans-serif", "monospace", "cursive", "fantasy",
                                          "initial", "system-ui"};
  for (const auto keyword : generic) if (iequalsAscii(name, keyword)) return true;
  return false;
}

template <typename Callback>
bool forEachPublisherDeclaration(std::string_view text, Callback callback) {
  size_t start = 0;
  unsigned depth = 0;
  char quote = 0;
  bool escaped = false;
  for (size_t i = 0; i <= text.size(); ++i) {
    if (i == text.size()) {
      if (quote || escaped || depth) return false;
      callback(trimAsciiWhitespace(text.substr(start, i - start)));
      return true;
    }
    const char c = text[i];
    if (escaped) { escaped = false; continue; }
    if (c == '\\') { escaped = true; continue; }
    if (quote) { if (c == quote) quote = 0; continue; }
    if (c == '\"' || c == '\'') { quote = c; continue; }
    if (c == '(') ++depth;
    else if (c == ')') { if (!depth) return false; --depth; }
    else if (c == ';' && !depth) {
      callback(trimAsciiWhitespace(text.substr(start, i - start)));
      start = i + 1;
    }
  }
  return false;
}

size_t publisherUrlClose(std::string_view text, size_t start) {
  unsigned depth = 1;
  char quote = 0;
  bool escaped = false;
  for (size_t i = start; i < text.size(); ++i) {
    const char c = text[i];
    if (escaped) { escaped = false; continue; }
    if (c == '\\') { escaped = true; continue; }
    if (quote) { if (c == quote) quote = 0; continue; }
    if (c == '\"' || c == '\'') quote = c;
    else if (c == '(') ++depth;
    else if (c == ')' && --depth == 0) return i;
  }
  return std::string_view::npos;
}
}  // namespace

void CssParser::parsePublisherDeclaration(const std::string_view decl, CssStyle& style) {
  const auto colon = decl.find(':');
  if (colon == std::string_view::npos || !iequalsAscii(trimAsciiWhitespace(decl.substr(0, colon)), "font-family"))
    return;
  const auto value = stripTrailingImportant(trimAsciiWhitespace(decl.substr(colon + 1)));
  if (value.empty()) return;
  style.defined.fontFamily = 1;
  style.fontFamily = 0;
  style.fontFamilyChoice = 0;
  uint8_t families[PublisherFontTable::MAX_ALTERNATIVES]{};
  uint8_t count = 0;
  bool stopped = false;
  const bool valid = forEachPublisherFamily(value, [&](std::string_view family, bool quoted, bool last) {
    if (stopped) return true;
    if (!quoted && (iequalsAscii(family, "inherit") || iequalsAscii(family, "unset"))) {
      if (count == 0 && last) style.defined.fontFamily = 0;
      stopped = true;
      return true;
    }
    if (!quoted && isPublisherGeneric(family)) { stopped = true; return true; }
    if (count == PublisherFontTable::MAX_ALTERNATIVES) return false;
    if (!publisherFonts_) publisherFonts_ = makeUniqueNoThrow<PublisherFontTable>();
    if (!publisherFonts_ || publisherFonts_->internFamily(family, families[count]) != PublisherFontTable::Result::Ok)
      return false;
    ++count;
    return true;
  });
  if (!valid) { ruleGrowthStopped_ = true; return; }
  if (!count) return;
  style.fontFamily = families[0];
  if (count > 1 && publisherFonts_->internChoice(families, count, style.fontFamilyChoice) != PublisherFontTable::Result::Ok)
    ruleGrowthStopped_ = true;
}

void CssParser::parsePublisherFace(const std::string_view declarations, const std::string_view baseDir) {
  std::string_view rawName, src;
  uint8_t style = 0;
  uint16_t weight = 400;
  bool weightSupported = true, styleSupported = true, stretchSupported = true, rangeSupported = true;
  if (!forEachPublisherDeclaration(declarations, [&](std::string_view decl) {
        const auto colon = decl.find(':');
        if (colon == std::string_view::npos) return;
        const auto property = trimAsciiWhitespace(decl.substr(0, colon));
        const auto value = trimAsciiWhitespace(decl.substr(colon + 1));
        if (iequalsAscii(property, "font-family"))
          rawName = value;
        else if (iequalsAscii(property, "font-weight")) {
          long numeric = 0;
          if (iequalsAscii(value, "normal")) numeric = 400;
          else if (iequalsAscii(value, "bold")) numeric = 700;
          else if (!tryParseNumber(value, numeric) || numeric < 1 || numeric > 1000) {
            weightSupported = false;
            return;
          }
          weightSupported = true;
          weight = static_cast<uint16_t>(numeric);
          if (weight >= 700) style |= 1;
          else style &= ~1;
        } else if (iequalsAscii(property, "font-style")) {
          styleSupported = true;
          if (iequalsAscii(value, "italic") || iequalsAscii(value, "oblique")) style |= 2;
          else if (iequalsAscii(value, "normal")) style &= ~2;
          else styleSupported = false;
        } else if (iequalsAscii(property, "unicode-range")) {
          // Range-aware selection is not implemented.
          rangeSupported = false;
        } else if (iequalsAscii(property, "font-stretch")) {
          // Do not bind a condensed or expanded face as normal width.
          stretchSupported = iequalsAscii(value, "normal");
        } else if (iequalsAscii(property, "src"))
          src = value;
      })) { ruleGrowthStopped_ = true; return; }
  if (rawName.empty() || !weightSupported || !styleSupported || !stretchSupported || !rangeSupported) return;
  char name[PublisherFontTable::MAX_NAME];
  size_t nameLength = 0;
  bool quoted = false;
  if (!normalizePublisherFamily(rawName, name, nameLength, quoted)) { ruleGrowthStopped_ = true; return; }
  for (size_t pos = 0; pos + 4 <= src.size();) {
    if (asciiToLower(src[pos]) != 'u' || asciiToLower(src[pos + 1]) != 'r' || asciiToLower(src[pos + 2]) != 'l' ||
        src[pos + 3] != '(') {
      ++pos;
      continue;
    }
    const size_t close = publisherUrlClose(src, pos + 4);
    if (close == std::string_view::npos) break;
    const auto url = publisherUnquote(src.substr(pos + 4, close - pos - 4));
    const auto dot = url.find_last_of('.');
    const auto extension = dot == std::string_view::npos ? std::string_view{} : url.substr(dot + 1);
    const bool unsupported = url.empty() || url.front() == '/' || url.find(":") != std::string_view::npos ||
                             url.find('\\') != std::string_view::npos || iequalsAscii(extension, "woff") ||
                             iequalsAscii(extension, "woff2") || iequalsAscii(extension, "svg");
    if (!unsupported) {
      if (!publisherFonts_) publisherFonts_ = makeUniqueNoThrow<PublisherFontTable>();
      uint8_t id = 0;
      if (!publisherFonts_ || publisherFonts_->internFamily({name, nameLength}, id) != PublisherFontTable::Result::Ok) {
        ruleGrowthStopped_ = true;
      } else if (!publisherFonts_->hasFace(id, style, baseDir, url, weight) &&
                 publisherFonts_->addFace(id, style, baseDir, url, weight) != PublisherFontTable::Result::Ok) {
        ruleGrowthStopped_ = true;
      }
      return;
    }
    pos = close + 1;
  }
}

// Style resolution

CssAncestor CssParser::makeAncestor(const std::string_view tagName, const std::string_view classAttr,
                                    const std::string_view idAttr) {
  CssAncestor ancestor;
  ancestor.tagHash = hashIgnoringAsciiCase(tagName);
  ancestor.idHash = idAttr.empty() ? 0 : hashIgnoringAsciiCase(idAttr);
  forEachDelimitedToken(classAttr, isAsciiWhitespace, [&](const std::string_view cls) {
    if (ancestor.classCount < CssAncestor::MAX_CLASSES) {
      ancestor.classHashes[ancestor.classCount++] = hashIgnoringAsciiCase(cls);
    }
  });
  return ancestor;
}

bool CssParser::resolvePublisherStyle(const std::string_view tagName, const std::string_view classAttr,
                                      const std::string_view idAttr, const CssExactAncestors& ancestors,
                                      const size_t ancestorCount, CssStyle& output, const bool firstLetter) const {
  if (ancestorCount != ancestors.depth()) return false;
  output = resolveStyleImpl(tagName, classAttr, idAttr, nullptr, ancestorCount, firstLetter, &ancestors);
  return true;
}

CssStyle CssParser::resolveStyleImpl(const std::string_view tagName, const std::string_view classAttr,
                                     const std::string_view idAttr, const CssAncestor* ancestors,
                                     const size_t ancestorCount, const bool firstLetter,
                                     const CssExactAncestors* exactAncestors) const {
  // Lookup borrows the stored rules and merges scalar fields without allocating.
  CssStyle result;
  if (entryCount_ == 0 || (firstLetter && !hasFirstLetterRules_)) return result;

  std::string_view classes[MAX_ELEMENT_CLASSES];
  size_t classCount = 0;
  forEachDelimitedToken(classAttr, isAsciiWhitespace, [&](const std::string_view cls) {
    if (classCount < MAX_ELEMENT_CLASSES) classes[classCount++] = cls;
  });
  sortIgnoringAsciiCase(classes, classCount);
  classCount = static_cast<size_t>(std::unique(classes, classes + classCount,
                                               [](const std::string_view a, const std::string_view b) {
                                                 return !lessIgnoringAsciiCase(a, b) && !lessIgnoringAsciiCase(b, a);
                                               }) -
                                   classes);

  struct Match {
    uint32_t specificity;
    uint16_t entryIndex;
  };
  Match matches[MAX_STYLE_MATCHES];
  size_t matchCount = 0;
  Match lastApplied{};
  bool hasLastApplied = false;
  // Selector text is appended in source order, including across stylesheets.
  const auto precedes = [this](const Match& a, const Match& b) {
    return a.specificity < b.specificity ||
           (a.specificity == b.specificity && sourceOrderAt(a.entryIndex) < sourceOrderAt(b.entryIndex));
  };
  const auto addMatch = [&](const uint32_t specificity, const uint16_t entryIndex) {
    const Match match{specificity, entryIndex};
    if (hasLastApplied && !precedes(lastApplied, match)) return;
    size_t position = 0;
    while (position < matchCount && precedes(matches[position], match)) ++position;
    if (position == MAX_STYLE_MATCHES) return;
    if (matchCount < MAX_STYLE_MATCHES) ++matchCount;
    for (size_t i = matchCount - 1; i > position; --i) matches[i] = matches[i - 1];
    matches[position] = match;
  };

  KeyPieces key;
  const auto lookup = [&](const uint32_t specificity) {
    bool exact = false;
    const size_t position = lowerBound(key, exact);
    for (size_t i = position; i < entryCount_ && compareEntryToPieces(entries_[i], key) == 0; ++i) {
      addMatch(specificity, static_cast<uint16_t>(i));
    }
    if (!hasContextualRules_ || ancestorCount == 0 || !key.add(CONTEXT_SEPARATOR)) return;
    for (size_t i = lowerBound(key, exact); i < entryCount_ && compareEntryToPieces(entries_[i], key, true) == 0; ++i) {
      const std::string_view context = selectorAt(i).substr(key.length);
      if (ancestorsMatch(context, ancestors, ancestorCount, exactAncestors)) {
        addMatch(specificity + contextSpecificity(context), static_cast<uint16_t>(i));
      }
    }
    key.count--;
    key.length -= CONTEXT_SEPARATOR.size();
  };

  const size_t subsetClassCount = std::min(classCount, MAX_COMPOUND_SUBSET_CLASSES);
  const bool useIdRules = hasIdRules_ && !idAttr.empty();
  // Process additional matches in bounded batches instead of dropping repeated rules.
  do {
    matchCount = 0;
    for (uint32_t withId = 0; withId <= (useIdRules ? 1u : 0u); ++withId) {
      for (uint32_t withTag = 0; withTag <= 1; ++withTag) {
        key = KeyPieces{};
        if (withTag) key.add(tagName);
        if (withId) {
          key.add(ID_MARKER);
          key.add(idAttr);
        }
        const KeyPieces base = key;
        const auto addPseudo = [&] {
          if (firstLetter) key.add(FIRST_LETTER_MARKER);
        };
        if (withTag || withId) {
          addPseudo();
          lookup(packSpecificity(withId, 0, withTag));
        }

        for (size_t i = 0; i < classCount; ++i) {
          key = base;
          key.add(CLASS_MARKER);
          key.add(classes[i]);
          addPseudo();
          lookup(packSpecificity(withId, 1, withTag));
        }

        if (!hasCompoundRules_) continue;
        for (uint32_t mask = 1; mask < (1u << subsetClassCount); ++mask) {
          const auto bits = static_cast<uint32_t>(__builtin_popcount(mask));
          if (bits < 2) continue;
          key = base;
          for (size_t i = 0; i < subsetClassCount; ++i) {
            if (mask & (1u << i)) {
              key.add(CLASS_MARKER);
              key.add(classes[i]);
            }
          }
          addPseudo();
          lookup(packSpecificity(withId, bits, withTag));
        }
      }
    }

    for (size_t i = 0; i < matchCount; ++i) {
      result.applyOver(stylePool_[entries_[matches[i].entryIndex].styleIndex]);
    }
    if (matchCount > 0) {
      lastApplied = matches[matchCount - 1];
      hasLastApplied = true;
    }
  } while (matchCount == MAX_STYLE_MATCHES);
  if (collectPublisherFonts_ && result.defined.fontFamily) {
    result.fontFamily = !publisherFonts_ ? 0 : result.fontFamilyChoice
        ? publisherFonts_->selectChoice(result.fontFamilyChoice) : publisherFonts_->selectFamily(result.fontFamily);
  }
  return result;
}

// Inline style parsing (static - doesn't need rule database)

CssStyle CssParser::parseInlineStyle(std::string_view styleValue, CssParser* families, bool* complete) {
  if (complete) *complete = true;
  if (!families || !families->publisherFonts_ || !families->publisherFonts_->faceCount())
    return parseDeclarations(styleValue);
  CssStyle style;
  bool valid = true;
  const bool declarationsValid = forEachPublisherDeclaration(styleValue, [&](std::string_view decl) {
    if (!valid) return;
    parseDeclarationIntoStyle(decl, style);
    const auto colon = decl.find(':');
    if (colon == std::string_view::npos || !iequalsAscii(trimAsciiWhitespace(decl.substr(0, colon)), "font-family"))
      return;
    const auto value = stripTrailingImportant(trimAsciiWhitespace(decl.substr(colon + 1)));
    if (value.empty()) return;
    style.defined.fontFamily = 1;
    style.fontFamily = 0;
    style.fontFamilyChoice = 0;
    bool stopped = false;
    uint8_t count = 0, seen = 0;
    uint8_t alternatives[PublisherFontTable::MAX_ALTERNATIVES]{};
    valid = forEachPublisherFamily(value, [&](std::string_view name, bool quoted, bool last) {
      if (stopped) return true;
      if (!quoted && (iequalsAscii(name, "inherit") || iequalsAscii(name, "unset"))) {
        if (!seen && last) style.defined.fontFamily = 0;
        stopped = true;
        return true;
      }
      if (!quoted && isPublisherGeneric(name)) { stopped = true; return true; }
      if (++seen > PublisherFontTable::MAX_ALTERNATIVES) return false;
      const auto id = families->publisherFonts_->findFamily(name);
      if (families->publisherFonts_->selectFamily(id)) alternatives[count++] = id;
      return true;
    });
    if (!valid || !count) return;
    style.fontFamily = alternatives[0];
    if (count > 1 && families->publisherFonts_->internChoice(alternatives, count, style.fontFamilyChoice) !=
                         PublisherFontTable::Result::Ok) valid = false;
  });
  if (!declarationsValid || !valid) {
    if (complete) *complete = false;
    return CssStyle{};
  }
  return style;
}

bool CssParser::collectInlinePublisherFamilies(std::string_view value, uint64_t& mask, CssStyle* visual) const {
  if (!publisherFonts_ || !publisherFonts_->faceCount()) return true;
  uint64_t collected = mask;
  CssStyle collectedVisual;
  bool valid = true;
  const bool declarationsValid = forEachPublisherDeclaration(value, [&](std::string_view decl) {
    if (!valid) return;
    const auto colon = decl.find(':');
    if (colon == std::string_view::npos) return;
    const auto property = trimAsciiWhitespace(decl.substr(0, colon));
    if (visual && (iequalsAscii(property, "font-weight") || iequalsAscii(property, "font-style")))
      parseDeclarationIntoStyle(decl, collectedVisual);
    if (!iequalsAscii(property, "font-family")) return;
    const auto familyList = stripTrailingImportant(trimAsciiWhitespace(decl.substr(colon + 1)));
    if (familyList.empty()) return;
    bool stopped = false;
    size_t seen = 0;
    valid = forEachPublisherFamily(familyList, [&](std::string_view name, bool quoted, bool) {
      if (stopped) return true;
      if (!quoted && (isPublisherGeneric(name) || iequalsAscii(name, "inherit") || iequalsAscii(name, "unset"))) {
        stopped = true;
        return true;
      }
      if (++seen > PublisherFontTable::MAX_ALTERNATIVES) return false;
      const uint8_t id = publisherFonts_->findFamily(name);
      if (publisherFonts_->selectFamily(id)) collected |= uint64_t(1) << (id - 1);
      return true;
    });
  });
  if (!declarationsValid || !valid) return false;
  mask = collected;
  if (visual) *visual = collectedVisual;
  return true;
}

// Cache serialization

// Cache file name (version is CssParser::CSS_CACHE_VERSION)
constexpr char rulesCache[] = "/css_rules.cache";
constexpr uint8_t PREVIOUS_CSS_CACHE_VERSION = 19;
constexpr uint8_t COMPACT_LEGACY_CSS_CACHE_VERSION = 20;
constexpr uint8_t CSS_CACHE_FLAG_PARTIAL = 1 << 0;
constexpr uint8_t CSS_CACHE_FLAG_PENDING = 1 << 1;
constexpr uint8_t CSS_CACHE_FLAG_PUBLISHER = 1 << 2;
constexpr uint8_t CSS_CACHE_FLAG_PUBLISHER_FACES = 1 << 3;
constexpr uint8_t CSS_CACHE_KNOWN_FLAGS =
    CSS_CACHE_FLAG_PARTIAL | CSS_CACHE_FLAG_PENDING | CSS_CACHE_FLAG_PUBLISHER | CSS_CACHE_FLAG_PUBLISHER_FACES;

// Bit 7 means the property is defined. Values 1..64 name exact families;
// 65..127 name ordered choices that the source loader must resolve at layout.
bool decodePublisherReference(uint8_t encoded, const PublisherFontTable* table, uint8_t& family, uint8_t& choice) {
  family = choice = 0;
  if (!(encoded & 0x80)) return encoded == 0;
  const uint8_t reference = encoded & 0x7f;
  if (!reference) return true;
  if (!table) return false;
  if (reference <= PublisherFontTable::MAX_FAMILIES) {
    if (reference > table->familyCount()) return false;
    family = reference;
    return true;
  }
  choice = static_cast<uint8_t>(reference - PublisherFontTable::MAX_FAMILIES);
  return choice <= table->choiceCount();
}

// Current CSS caches bind their complete payload to a fresh 128-bit layout
// generation. CRC catches torn or altered payload/header bytes; the random
// generation provides identity, not authentication. Legacy v19/v20 caches
// remain readable only for the automatic upgrade.
constexpr size_t CSS_GENERATION_BYTES = 16;
constexpr size_t CSS_PREFIX_BYTES = 4 + CSS_GENERATION_BYTES;
constexpr size_t CSS_HEADER_BYTES = CSS_PREFIX_BYTES + sizeof(uint32_t);

enum class CssCheckResult { Valid, Invalid, Unavailable };

CssCheckResult validateCurrentCssCache(HalFile& file) {
  const size_t size = file.size();
  uint8_t header[CSS_HEADER_BYTES]{};
  if (size < CSS_HEADER_BYTES) return CssCheckResult::Invalid;
  if (!file.seek(0) || file.read(header, sizeof(header)) != sizeof(header)) return CssCheckResult::Unavailable;
  bool nonzero = false;
  for (size_t i = 4; i < CSS_PREFIX_BYTES; ++i) nonzero |= header[i] != 0;
  if (header[0] != CssParser::CSS_CACHE_VERSION || !nonzero) return CssCheckResult::Invalid;
  uint32_t expected = 0;
  memcpy(&expected, header + CSS_PREFIX_BYTES, sizeof(expected));
  uint32_t crc = esp_rom_crc32_le(0, header, CSS_PREFIX_BYTES);
  uint8_t buffer[256];
  size_t remaining = size - sizeof(header);
  while (remaining) {
    const size_t chunk = std::min(remaining, sizeof(buffer));
    const int read = file.read(buffer, chunk);
    if (read <= 0 || static_cast<size_t>(read) > chunk) return CssCheckResult::Unavailable;
    crc = esp_rom_crc32_le(crc, buffer, static_cast<uint32_t>(read));
    remaining -= static_cast<size_t>(read);
  }
  if (crc != expected) return CssCheckResult::Invalid;
  return file.seek(0) ? CssCheckResult::Valid : CssCheckResult::Unavailable;
}

bool CssParser::readCacheGeneration(CacheGeneration& generation) const {
  HalStorage::ExclusiveStorage storageLock;
  HalFile file;
  if (cachePath.empty() || !cssCacheTransaction::recover(cachePath) ||
      !Storage.openFileForRead("CSS", cachePath + rulesCache, file) ||
      validateCurrentCssCache(file) != CssCheckResult::Valid || !file.seek(4) ||
      file.read(generation.data(), generation.size()) != static_cast<int>(generation.size())) return false;
  return file.close();
}

bool CssParser::hasCache() const { return Storage.exists((cachePath + rulesCache).c_str()); }

CssParser::CacheStatus CssParser::inspectCache() const {
  HalStorage::ExclusiveStorage storageLock;
  validatedGenerationValid_ = false;
  if (cachePath.empty()) return CacheStatus::Missing;
  const std::string finalPath = cachePath + rulesCache;
  if (!cssCacheTransaction::recover(cachePath)) return CacheStatus::Unavailable;
  if (!hasCache()) {
    return cssCacheTransaction::definitelyAbsent(finalPath) ? CacheStatus::Missing : CacheStatus::Unavailable;
  }
  HalFile file;
  if (!Storage.openFileForRead("CSS", finalPath, file)) return CacheStatus::Unavailable;

  uint8_t version = 0, flags = 0;
  uint16_t ruleCount = 0;
  if (file.read(&version, 1) != 1) return CacheStatus::Unavailable;
  if (version != CSS_CACHE_VERSION && version != PREVIOUS_CSS_CACHE_VERSION &&
      version != COMPACT_LEGACY_CSS_CACHE_VERSION) return CacheStatus::Invalid;
  if (file.read(&flags, 1) != 1 || file.read(&ruleCount, sizeof(ruleCount)) != sizeof(ruleCount))
    return CacheStatus::Unavailable;
  if ((flags & ~CSS_CACHE_KNOWN_FLAGS) != 0 || ruleCount > MAX_RULES) return CacheStatus::Invalid;
  const bool partial = (flags & CSS_CACHE_FLAG_PARTIAL) != 0;
  const bool pending = (flags & CSS_CACHE_FLAG_PENDING) != 0;
  const bool publisher = (flags & CSS_CACHE_FLAG_PUBLISHER) != 0;
  const bool hasFaces = (flags & CSS_CACHE_FLAG_PUBLISHER_FACES) != 0;
  if ((hasFaces && !publisher) || (publisher && version != CSS_CACHE_VERSION) ||
      (pending && (!partial || version != CSS_CACHE_VERSION)))
    return CacheStatus::Invalid;
  CacheGeneration generation{};
  uint32_t expectedCrc = 0, crc = 0;
  if (version == CSS_CACHE_VERSION) {
    if (file.read(generation.data(), generation.size()) != static_cast<int>(generation.size()) ||
        file.read(&expectedCrc, sizeof(expectedCrc)) != sizeof(expectedCrc)) return CacheStatus::Unavailable;
    if (std::all_of(generation.begin(), generation.end(), [](uint8_t b) { return b == 0; }))
      return CacheStatus::Invalid;
    crc = esp_rom_crc32_le(0, &version, sizeof(version));
    crc = esp_rom_crc32_le(crc, &flags, sizeof(flags));
    crc = esp_rom_crc32_le(crc, reinterpret_cast<const uint8_t*>(&ruleCount), sizeof(ruleCount));
    crc = esp_rom_crc32_le(crc, generation.data(), generation.size());
  }
  if (version == PREVIOUS_CSS_CACHE_VERSION) {
    // Complete old caches are checked during the one-time upgrade.
    if (!partial) return file.close() ? (collectPublisherFonts_ ? CacheStatus::NeedsPublisherSource
                                                                : CacheStatus::LegacyComplete)
                                      : CacheStatus::Unavailable;
    size_t selectorBytes = 0;
    for (uint16_t i = 0; i < ruleCount; ++i) {
      uint16_t length = 0;
      if (file.read(&length, sizeof(length)) != sizeof(length)) return CacheStatus::Unavailable;
      if (length == 0 || length > MAX_STORED_KEY_LENGTH) return CacheStatus::Invalid;
      selectorBytes += length;
      if (selectorBytes > SELECTOR_POOL_CAP || static_cast<size_t>(file.available()) < length + STYLE_WIRE_BYTES)
        return CacheStatus::Invalid;
      if (!file.seekCur(length + STYLE_WIRE_BYTES)) return CacheStatus::Unavailable;
    }
    if (file.available() != 0) return CacheStatus::Invalid;
    return file.close() ? (collectPublisherFonts_ ? CacheStatus::NeedsPublisherSource : CacheStatus::Partial)
                        : CacheStatus::Unavailable;
  }

  struct Scratch {
    char current[MAX_STORED_KEY_LENGTH];
    char previous[MAX_STORED_KEY_LENGTH];
    uint8_t wire[STYLE_WIRE_BYTES];
    CssStyle style;
  };
  auto scratch = makeUniqueNoThrow<Scratch>();
  if (!scratch) return CacheStatus::LowMemory;
  serialization::BufferedFileReader reader(file, 1024);
  const size_t checkedFileSize = file.size();
  bool truncated = false;
  auto read = [&reader, checkedFileSize, &crc, &truncated, version](void* dest, size_t size) {
    const size_t position = reader.position();
    const size_t fileSize = checkedFileSize;
    if (position > fileSize || size > fileSize - position) { truncated = true; return false; }
    if (reader.read(dest, size) != size) return false;
    if (version == CSS_CACHE_VERSION)
      crc = esp_rom_crc32_le(crc, static_cast<const uint8_t*>(dest), static_cast<uint32_t>(size));
    return true;
  };
  std::unique_ptr<PublisherFontTable> inspectedFonts;
  if (hasFaces) {
    const auto result = publisherFontCache::readOptional(
        [](void* context, uint8_t* data, size_t size) {
          return (*static_cast<decltype(read)*>(context))(data, size);
        }, &read, inspectedFonts);
    if (result == publisherFontCache::Result::OutOfMemory) return CacheStatus::LowMemory;
    if (result == publisherFontCache::Result::Invalid) return CacheStatus::Invalid;
    if (result == publisherFontCache::Result::Unavailable)
      return truncated ? CacheStatus::Invalid : CacheStatus::Unavailable;
    if (!inspectedFonts || !inspectedFonts->faceCount()) return CacheStatus::Invalid;
  }
  uint16_t styleCount = 0;
  if (!read(&styleCount, sizeof(styleCount))) return truncated ? CacheStatus::Invalid : CacheStatus::Unavailable;
  if (styleCount > MAX_UNIQUE_STYLES || (ruleCount && !styleCount)) return CacheStatus::Invalid;
  for (uint16_t i = 0; i < styleCount; ++i) {
    if (!read(scratch->wire, sizeof(scratch->wire))) return truncated ? CacheStatus::Invalid : CacheStatus::Unavailable;
    if (!decodeStyleWire(scratch->wire, scratch->style)) return CacheStatus::Invalid;
    if (hasFaces) {
      uint8_t family = 0;
      if (!read(&family, 1)) return truncated ? CacheStatus::Invalid : CacheStatus::Unavailable;
      uint8_t familyId = 0, choiceId = 0;
      if (!decodePublisherReference(family, inspectedFonts.get(), familyId, choiceId)) return CacheStatus::Invalid;
    }
  }
  size_t selectorBytes = 0;
  uint16_t previousLength = 0;
  for (uint16_t i = 0; i < ruleCount; ++i) {
    uint16_t header[2] = {};
    if (!read(header, sizeof(header))) return truncated ? CacheStatus::Invalid : CacheStatus::Unavailable;
    if (header[0] == 0 || header[0] > MAX_STORED_KEY_LENGTH || header[1] >= styleCount)
      return CacheStatus::Invalid;
    if (!read(scratch->current, header[0])) return truncated ? CacheStatus::Invalid : CacheStatus::Unavailable;
    const uint16_t length = header[0];
    selectorBytes += length;
    if (selectorBytes > SELECTOR_POOL_CAP) return CacheStatus::Invalid;
    for (uint16_t j = 0; j < length; ++j) scratch->current[j] = asciiToLower(scratch->current[j]);
    if (length == previousLength && memcmp(scratch->current, scratch->previous, length) == 0)
      return CacheStatus::Invalid;
    memcpy(scratch->previous, scratch->current, length);
    previousLength = length;
  }
  if (reader.position() != file.size()) return CacheStatus::Invalid;
  if (version == CSS_CACHE_VERSION && crc != expectedCrc) return CacheStatus::Invalid;
  if (!file.close()) return CacheStatus::Unavailable;
  if (collectPublisherFonts_ && !publisher && !pending) return CacheStatus::NeedsPublisherSource;
  if (version == CSS_CACHE_VERSION) {
    validatedGeneration_ = generation;
    validatedGenerationValid_ = true;
  }
  return pending ? CacheStatus::Pending : partial ? CacheStatus::Partial
                 : version == COMPACT_LEGACY_CSS_CACHE_VERSION ? CacheStatus::LegacyComplete : CacheStatus::Complete;
}

bool CssParser::saveToCache(const bool complete, const bool pending) const {
  if (complete && publisherCollectionIncomplete_) return false;
  if (cachePath.empty() || (complete && pending)) {
    return false;
  }

  const bool publisher = collectPublisherFonts_ || hasPublisherPayload_;
  const bool hasFaces = publisher && publisherFonts_ && publisherFonts_->faceCount();
  bool compactFamilies = false;
  if (publisher && !hasFaces) {
    for (uint16_t i = 0; i < styleCount_; ++i) compactFamilies |= stylePool_[i].defined.fontFamily;
  }
  // Preserve the live parser on failure or if more stylesheets arrive later.
  // Family-only rules cannot affect rendering when the complete table has no faces.
  constexpr uint16_t dropped = UINT16_MAX;
  std::unique_ptr<uint16_t[]> stylePlan;
  uint16_t writtenStyles = styleCount_;
  if (compactFamilies) {
    stylePlan = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(styleCount_) * 2);
    if (!stylePlan) return false;
    auto* const remap = stylePlan.get();
    auto* const representatives = remap + styleCount_;
    writtenStyles = 0;
    for (uint16_t i = 0; i < styleCount_; ++i) {
      CssStyle style = stylePool_[i];
      style.fontFamily = 0;
      style.defined.fontFamily = 0;
      if (!style.defined.anySet()) { remap[i] = dropped; continue; }
      uint8_t encoded[STYLE_WIRE_BYTES];
      encodeStyleWire(style, encoded);
      uint16_t match = writtenStyles;
      for (uint16_t j = 0; j < writtenStyles; ++j) {
        uint8_t candidate[STYLE_WIRE_BYTES];
        encodeStyleWire(stylePool_[representatives[j]], candidate);
        if (memcmp(encoded, candidate, sizeof(encoded)) == 0) { match = j; break; }
      }
      if (match == writtenStyles) representatives[writtenStyles++] = i;
      remap[i] = match;
    }
  }

  // Preserve source order on reload; the bounded index can exceed the task's stack budget.
  auto sourceOrder = entryCount_ > 0 ? makeUniqueNoThrow<uint16_t[]>(entryCount_) : nullptr;
  if (entryCount_ > 0 && !sourceOrder) {
    LOG_ERR("CSS", "OOM sorting CSS cache rules");
    return false;
  }
  uint16_t writtenRules = 0;
  for (uint16_t i = 0; i < entryCount_; ++i) {
    if (!compactFamilies || stylePlan[entries_[i].styleIndex] != dropped) sourceOrder[writtenRules++] = i;
  }
  if (writtenRules > 1) {
    std::sort(sourceOrder.get(), sourceOrder.get() + writtenRules,
              [this](const uint16_t a, const uint16_t b) { return sourceOrderAt(a) < sourceOrderAt(b); });
  }

  HalStorage::ExclusiveStorage storageLock;
  if (!cssCacheTransaction::recover(cachePath)) return false;
  cssCacheTransaction::Generation generation{};
  esp_fill_random(generation.data(), generation.size());
  if (!cssCacheTransaction::begin(cachePath, generation)) return false;
  const auto stage = cssCacheTransaction::stagePath(cachePath);
  HalFile file = Storage.open(stage.c_str(), O_RDWR | O_CREAT | O_EXCL);
  if (!file) return false;  // A durable receipt permits retry after restart.

  bool writeOk = true;
  uint32_t checksum = 0;
  const auto writeBytes = [&file, &writeOk, &checksum](const void* data, const size_t size) {
    if (!writeOk || !size) return;
    if (file.write(data, size) != size) {
      writeOk = false;
      return;
    }
    checksum = esp_rom_crc32_le(checksum, static_cast<const uint8_t*>(data), static_cast<uint32_t>(size));
  };
  // Write the complete owner-bearing prefix in one operation. An incomplete
  // prefix remains ambiguous; a full matching generation is recoverable.
  uint8_t prefix[CSS_PREFIX_BYTES]{};
  prefix[0] = CssParser::CSS_CACHE_VERSION;
  prefix[1] = (complete ? 0 : CSS_CACHE_FLAG_PARTIAL) | (pending ? CSS_CACHE_FLAG_PENDING : 0) |
              (publisher ? CSS_CACHE_FLAG_PUBLISHER : 0) | (hasFaces ? CSS_CACHE_FLAG_PUBLISHER_FACES : 0);
  const uint16_t ruleCount = writtenRules;
  memcpy(prefix + 2, &ruleCount, sizeof(ruleCount));
  memcpy(prefix + 4, generation.data(), generation.size());
  writeBytes(prefix, sizeof(prefix));
  const uint32_t checksumPlaceholder = 0;
  if (writeOk && file.write(&checksumPlaceholder, sizeof(checksumPlaceholder)) != sizeof(checksumPlaceholder))
    writeOk = false;

  if (hasFaces) {
    auto writePublisher = [&writeBytes, &writeOk](const uint8_t* data, size_t size) {
      writeBytes(data, size);
      return writeOk;
    };
    if (!publisherFontCache::write(*publisherFonts_, [](void* context, const uint8_t* data, size_t size) {
          return (*static_cast<decltype(writePublisher)*>(context))(data, size);
        }, &writePublisher)) writeOk = false;
  }
  // Store each interned style once, then refer to it from source-ordered rules.
  writeBytes(&writtenStyles, sizeof(writtenStyles));
  for (uint16_t i = 0; i < writtenStyles; ++i) {
    struct StylePayload { uint8_t wire[STYLE_WIRE_BYTES]; uint8_t family; } payload{};
    static_assert(sizeof(StylePayload) == STYLE_WIRE_BYTES + 1);
    const uint16_t index = compactFamilies ? stylePlan[styleCount_ + i] : i;
    const auto& style = stylePool_[index];
    encodeStyleWire(style, payload.wire);
    if (hasFaces) {
      const uint8_t count = publisherFonts_->familyCount();
      if (style.fontFamily > count || style.fontFamilyChoice > publisherFonts_->choiceCount() ||
          (!style.defined.fontFamily && (style.fontFamily || style.fontFamilyChoice))) writeOk = false;
      const uint8_t reference = style.fontFamilyChoice
          ? static_cast<uint8_t>(PublisherFontTable::MAX_FAMILIES + style.fontFamilyChoice) : style.fontFamily;
      payload.family = style.defined.fontFamily ? static_cast<uint8_t>(0x80 | reference) : 0;
    }
    writeBytes(&payload, hasFaces ? sizeof(payload) : sizeof(payload.wire));
  }

  // Write each rule: selector string and style index.
  for (uint16_t i = 0; i < writtenRules; ++i) {
    const uint16_t entryIndex = sourceOrder[i];
    const std::string_view selector = selectorAt(entryIndex);
    // Write selector string (length-prefixed)
    const uint16_t styleIndex = entries_[entryIndex].styleIndex;
    const uint16_t header[] = {static_cast<uint16_t>(selector.size()),
                               compactFamilies ? stylePlan[styleIndex] : styleIndex};
    writeBytes(header, sizeof(header));
    writeBytes(selector.data(), selector.size());
    if (!writeOk) break;
  }

  // A synced stage is promoted only through the durable checked receipt.
  if (!writeOk || !file.seek(CSS_PREFIX_BYTES) || file.write(&checksum, sizeof(checksum)) != sizeof(checksum) ||
      !file.sync() || !file.close()) {
    file.close();
    return false;
  }
#if defined(SIMULATOR)
  cssCacheTransaction::simulatePowerCut("after-stage-sync");
#endif
  if (!cssCacheTransaction::markReady(cachePath, generation) || !cssCacheTransaction::finishReadyUnderLock(cachePath)) return false;
  validatedGeneration_ = generation;
  validatedGenerationValid_ = true;
  LOG_DBG("CSS", "Saved %u rules to %s cache", ruleCount, complete ? "complete" : "partial");
  return true;
}

CssParser::CacheLoadResult CssParser::loadFromCache() {
  HalStorage::ExclusiveStorage storageLock;
  validatedGenerationValid_ = false;
  if (cachePath.empty()) {
    return CacheLoadResult::Invalid;
  }

  if (!cssCacheTransaction::recover(cachePath)) return CacheLoadResult::Unavailable;
  HalFile file;
  if (!Storage.openFileForRead("CSS", cachePath + rulesCache, file)) return CacheLoadResult::Unavailable;

  // Clear existing rules
  clear();

  // Read and verify version
  uint8_t version = 0;
  if (file.read(&version, 1) != 1) return CacheLoadResult::Unavailable;
  if (version != CSS_CACHE_VERSION && version != PREVIOUS_CSS_CACHE_VERSION &&
      version != COMPACT_LEGACY_CSS_CACHE_VERSION) {
    LOG_DBG("CSS", "Cache version mismatch (got %u, expected %u)", version, CssParser::CSS_CACHE_VERSION);
    return CacheLoadResult::Invalid;
  }

  uint8_t flags = 0;
  if (file.read(&flags, sizeof(flags)) != sizeof(flags)) return CacheLoadResult::Unavailable;
  if ((flags & ~CSS_CACHE_KNOWN_FLAGS) != 0 || (flags & CSS_CACHE_FLAG_PENDING)) return CacheLoadResult::Invalid;
  const bool publisher = (flags & CSS_CACHE_FLAG_PUBLISHER) != 0;
  const bool hasFaces = (flags & CSS_CACHE_FLAG_PUBLISHER_FACES) != 0;
  if ((hasFaces && !publisher) || (publisher && version != CSS_CACHE_VERSION) ||
      (collectPublisherFonts_ && (!publisher || (flags & CSS_CACHE_FLAG_PARTIAL))))
    return CacheLoadResult::Invalid;

  // Read rule count
  uint16_t ruleCount = 0;
  if (file.read(&ruleCount, sizeof(ruleCount)) != sizeof(ruleCount)) return CacheLoadResult::Unavailable;

  CacheGeneration generation{};
  uint32_t expectedCrc = 0, crc = 0;
  if (version == CSS_CACHE_VERSION) {
    if (file.read(generation.data(), generation.size()) != static_cast<int>(generation.size()) ||
        file.read(&expectedCrc, sizeof(expectedCrc)) != sizeof(expectedCrc)) return CacheLoadResult::Unavailable;
    if (std::all_of(generation.begin(), generation.end(), [](uint8_t b) { return b == 0; }))
      return CacheLoadResult::Invalid;
    crc = esp_rom_crc32_le(0, &version, sizeof(version));
    crc = esp_rom_crc32_le(crc, &flags, sizeof(flags));
    crc = esp_rom_crc32_le(crc, reinterpret_cast<const uint8_t*>(&ruleCount), sizeof(ruleCount));
    crc = esp_rom_crc32_le(crc, generation.data(), generation.size());
  }
  const size_t checkedFileSize = file.size();
  bool truncated = false;
  auto readBody = [&file, checkedFileSize, &crc, &truncated, version](void* data, size_t size) {
    const size_t position = file.position();
    const size_t fileSize = checkedFileSize;
    if (position > fileSize || size > fileSize - position) { truncated = true; return false; }
    if (file.read(data, size) != static_cast<int>(size)) return false;
    if (version == CSS_CACHE_VERSION)
      crc = esp_rom_crc32_le(crc, static_cast<const uint8_t*>(data), static_cast<uint32_t>(size));
    return true;
  };
  std::unique_ptr<PublisherFontTable> loadedFonts;
  if (hasFaces) {
    const auto result = publisherFontCache::readOptional(
        [](void* context, uint8_t* data, size_t size) {
          return (*static_cast<decltype(readBody)*>(context))(data, size);
        }, &readBody, loadedFonts);
    if (result != publisherFontCache::Result::Ok) {
      clear();
      if (result == publisherFontCache::Result::OutOfMemory) return CacheLoadResult::LowMemory;
      if (result == publisherFontCache::Result::Unavailable && !truncated) return CacheLoadResult::Unavailable;
      return CacheLoadResult::Invalid;
    }
    if (!loadedFonts || !loadedFonts->faceCount()) return CacheLoadResult::Invalid;
  }
  if (ruleCount > MAX_RULES) {
    LOG_DBG("CSS", "Invalid cache rule count (%u > %zu)", ruleCount, MAX_RULES);
    clear();
    return CacheLoadResult::Invalid;
  }

  const PoolResult entryCapacityResult = ensureEntryCapacity(ruleCount);
  if (entryCapacityResult == PoolResult::OutOfMemory) {
    clear();
    return CacheLoadResult::LowMemory;
  }
  if (entryCapacityResult == PoolResult::Limit) {
    clear();
    return CacheLoadResult::Invalid;
  }

  if (version == PREVIOUS_CSS_CACHE_VERSION) {
    // Keep the one-time legacy decoder off the normal loader's stack frame.
    const auto loadPrevious = [this, &file, ruleCount]() __attribute__((noinline)) -> CacheLoadResult {
      struct Scratch {
        char selector[MAX_STORED_KEY_LENGTH];
        uint8_t wire[STYLE_WIRE_BYTES];
        CssStyle style;
      };
      auto scratch = ruleCount ? makeUniqueNoThrow<Scratch>() : nullptr;
      if (ruleCount && !scratch) {
        clear();
        return CacheLoadResult::LowMemory;
      }
      for (uint16_t i = 0; i < ruleCount; ++i) {
        uint16_t length = 0;
        if (file.read(&length, sizeof(length)) != sizeof(length)) {
          clear();
          return CacheLoadResult::Unavailable;
        }
        if (length == 0 || length > MAX_STORED_KEY_LENGTH) {
          clear();
          return CacheLoadResult::Invalid;
        }
        if (file.read(scratch->selector, length) != length ||
            file.read(scratch->wire, sizeof(scratch->wire)) != sizeof(scratch->wire)) {
          clear();
          return CacheLoadResult::Unavailable;
        }
        if (!decodeStyleWire(scratch->wire, scratch->style)) {
          clear();
          return CacheLoadResult::Invalid;
        }
        KeyPieces key;
        key.add(std::string_view(scratch->selector, length));
        const auto result = insertOrMerge(key, scratch->style);
        if (result != RuleInsertResult::Inserted) {
          clear();
          return result == RuleInsertResult::OutOfMemory ? CacheLoadResult::LowMemory : CacheLoadResult::Invalid;
        }
      }
      if (file.available() != 0) {
        clear();
        return CacheLoadResult::Invalid;
      }
      return CacheLoadResult::Complete;
    };
    return loadPrevious();
  }

  {
    uint16_t styleCount = 0;
    if (!readBody(&styleCount, sizeof(styleCount))) {
      clear();
      return truncated ? CacheLoadResult::Invalid : CacheLoadResult::Unavailable;
    }
    if (styleCount > MAX_UNIQUE_STYLES || (ruleCount && !styleCount)) {
      clear();
      return CacheLoadResult::Invalid;
    }
    const auto capacity = ensureStyleCapacity(styleCount);
    if (capacity != PoolResult::Ready) {
      clear();
      return capacity == PoolResult::OutOfMemory ? CacheLoadResult::LowMemory : CacheLoadResult::Invalid;
    }
    for (uint16_t i = 0; i < styleCount; ++i) {
      struct StylePayload { uint8_t wire[STYLE_WIRE_BYTES]; uint8_t family; } payload{};
      static_assert(sizeof(StylePayload) == STYLE_WIRE_BYTES + 1);
      if (!readBody(&payload, hasFaces ? sizeof(payload) : sizeof(payload.wire))) {
        clear();
        return truncated ? CacheLoadResult::Invalid : CacheLoadResult::Unavailable;
      }
      if (!decodeStyleWire(payload.wire, stylePool_[i])) {
        clear();
        return CacheLoadResult::Invalid;
      }
      if (hasFaces) {
        const uint8_t reference = payload.family;
        uint8_t family = 0, choice = 0;
        if (!decodePublisherReference(reference, loadedFonts.get(), family, choice)) {
          clear();
          return CacheLoadResult::Invalid;
        }
        stylePool_[i].defined.fontFamily = (reference & 0x80) != 0;
        stylePool_[i].fontFamily = family;
        stylePool_[i].fontFamilyChoice = choice;
      }
    }
    styleCount_ = styleCount;
  }

  // Append in source order, then sort the index once. This preserves cascade
  // order in the offsets without moving the index for every inserted rule.
  uint16_t previousLength = 0;
  uint32_t previousOffset = 0;
  for (uint16_t i = 0; i < ruleCount; ++i) {
    uint16_t header[2] = {};
    if (!readBody(header, sizeof(header))) {
      clear();
      return truncated ? CacheLoadResult::Invalid : CacheLoadResult::Unavailable;
    }
    if (header[0] == 0 || header[0] > MAX_STORED_KEY_LENGTH || header[1] >= styleCount_) {
      clear();
      return CacheLoadResult::Invalid;
    }
    const uint16_t length = header[0];
    const size_t required = static_cast<size_t>(selectorPoolSize_) + length;
    const auto capacity = ensureSelectorPoolCapacity(required);
    if (capacity != PoolResult::Ready) {
      clear();
      return capacity == PoolResult::OutOfMemory ? CacheLoadResult::LowMemory : CacheLoadResult::Invalid;
    }
    char* destination = selectorPool_.get() + selectorPoolSize_;
    if (!readBody(destination, length)) {
      clear();
      return truncated ? CacheLoadResult::Invalid : CacheLoadResult::Unavailable;
    }
    for (uint16_t j = 0; j < length; ++j) destination[j] = asciiToLower(destination[j]);
    if (length == previousLength && memcmp(destination, selectorPool_.get() + previousOffset, length) == 0) {
      clear();
      return CacheLoadResult::Invalid;
    }
    previousOffset = selectorPoolSize_;
    previousLength = length;
    entries_[entryCount_++] = {selectorPoolSize_, header[1], length};
    selectorPoolSize_ = static_cast<uint32_t>(required);
    noteRuleShape(std::string_view(destination, length));
  }
  if (entryCount_ > 1) {
    std::sort(entries_.get(), entries_.get() + entryCount_, [this](const SelectorEntry& a, const SelectorEntry& b) {
      const auto aKey = std::string_view(selectorPool_.get() + a.offset, a.length);
      const auto bKey = std::string_view(selectorPool_.get() + b.offset, b.length);
      const int order = aKey.compare(bKey);
      return order != 0 ? order < 0 : a.offset > b.offset;
    });
  }

  if (file.available() != 0 || (version == CSS_CACHE_VERSION && crc != expectedCrc)) {
    clear();
    return CacheLoadResult::Invalid;
  }
  if (!file.close()) {
    clear();
    return CacheLoadResult::Unavailable;
  }
  if (publisher) {
    publisherFonts_ = std::move(loadedFonts);
    hasPublisherPayload_ = true;
  }
  if (version == CSS_CACHE_VERSION) {
    validatedGeneration_ = generation;
    validatedGenerationValid_ = true;
  }

  const bool partial = (flags & CSS_CACHE_FLAG_PARTIAL) != 0;
  LOG_DBG("CSS", "Loaded %u rules from %s cache", ruleCount, partial ? "partial" : "complete");
  return CacheLoadResult::Complete;
}
