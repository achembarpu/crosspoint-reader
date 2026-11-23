#pragma once

#include <Utf8.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Shared CJK break-opportunity rules. Used by ParsedText (line breaking of body text) and by
// TextBlock (splitting a ruby annotation into the same "characters" for ruby-align: space-around).
namespace CjkBreaks {

// True when a line break is not allowed before the CJK punctuation codepoint
bool isNoBreakBeforeCjkPunctuation(const uint32_t cp);

// True when a line break is not allowed after the CJK punctuation codepoint
bool isNoBreakAfterCjkPunctuation(const uint32_t cp);

// True when a line break is allowed between two adjacent codepoints (UAX#14-like CJK rules).
bool boundaryAllowsBreak(uint32_t leftCp, uint32_t rightCp);

// Same as boundaryAllowsBreak, but Hangul boundaries are not gap-less break opportunities
// (Korean separates words with spaces).
bool hasBreakOpportunityBetween(uint32_t leftCp, uint32_t rightCp);

// Scans twice so callers can reserve exactly once and then consume offsets
// without holding a temporary vector alongside their output. `text` must
// remain unchanged until iteration ends.
class CharacterBreaks {
 public:
  explicit CharacterBreaks(const std::string& text);
  size_t size() const { return count_; }
  bool next(size_t& offset) {
    if (count_ == 0) return false;
    while (*next_) {
      const size_t currentOffset = static_cast<size_t>(next_ - start_);
      const uint32_t current = utf8NextCodepoint(&next_);
      if (current == 0) break;
      const bool allowed = hasBreakOpportunityBetween(previous_, current);
      previous_ = current;
      if (allowed) {
        offset = currentOffset;
        return true;
      }
    }
    return false;
  }

 private:
  const unsigned char* start_;
  const unsigned char* next_;
  uint32_t previous_;
  size_t count_;
};

// Byte offsets inside `text` where it splits into tokens. Empty => the text is a single token.
// Combining marks and no-break punctuation stay attached to their neighbour.
std::vector<size_t> characterBreakByteOffsets(const std::string& text);

}  // namespace CjkBreaks
