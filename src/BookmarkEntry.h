#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// A single bookmark entry — a position in a book.
struct BookmarkEntry {
  static constexpr std::size_t MAX_NAME_LENGTH = 128;

  std::string xpath;    // XPath-like progress string
  std::string summary;  // First few words of a page to help identify it
  std::string name;     // Optional user-provided label
  float percentage;     // Progress percentage (0.0 to 1.0)

  uint16_t computedSpineIndex = 0;        // Spine index at the time of bookmarking
  uint16_t computedChapterPageCount = 0;  // Total page count of the chapter at the time of bookmarking
  uint16_t computedChapterProgress = 0;   // Number of pages into the chapter at the time of bookmarking

  // Exact visible-codepoint offset of the bookmarked page within its spine. Unlike the page
  // number above it is immune to re-pagination, so it lands on the right page under any
  // font/margin/orientation. Absent (hasVisibleTextOffset == false) for pre-offset bookmarks.
  // Legacy flat filenames do not prove which book owns the record.
  // These rows are displayed read-only and are never copied into snapshots.
  bool unverifiedOwnership = false;
  bool hasVisibleTextOffset = false;
  uint32_t visibleTextOffset = 0;

  // The sync server already holds this bookmark, so only its removal needs uploading.
  bool synced = false;
  // Older text offsets could have been captured on image-only pages.
  // Set only when creation checked that the offset identifies a text page.
  bool verifiedTextPosition = false;

  // Image-only pages can have identical text offsets. These four fields
  // identify an occurrence in the source chapter and the chapter it belongs to.
  bool hasImagePosition = false;
  bool malformedImagePosition = false;
  uint32_t imageSourceOffset = 0;
  uint32_t imageOccurrence = 0;
  uint32_t imageChapterCrc = 0;
  uint32_t imageChapterSize = 0;
};
