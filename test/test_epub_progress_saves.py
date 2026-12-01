"""Exercise the reader's actual progress-save decision with a partial chapter."""

import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "src/activities/reader/EpubReaderActivity.cpp").read_text()
decision = "const int estimatedPageCount =" + source.split("const int estimatedPageCount =", 1)[1].split(
    "\n\n  showPendingSyncSaveError();", 1
)[0]
signature = "bool EpubReaderActivity::saveProgress("
save_method = (signature + source.split(signature, 1)[1].split(
    "\n\nvoid EpubReaderActivity::rememberCurrentContentOffset()", 1
)[0]).replace("EpubReaderActivity::", "Reader::")

harness = r"""
#include <cassert>
#include <cstdint>
#include <optional>

struct Section {
  int currentPage = 2;
  int pageCount = 10;
  int estimate = 100;
  int estimatedTotalPages() const { return estimate; }
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t) const { return 44; }
};

struct Epub {
  int writes = 0;
  int writtenCount = -1;
  bool writeSucceeds = true;
  bool canonicalExists = false;
  const char* getCachePath() const { return "/cache"; }
};

namespace ProgressFile {
bool preserve(const char*, const uint8_t*, size_t) { return true; }
}

namespace EpubReaderUtils {
bool saveProgress(Epub& epub, int, int, int count, std::optional<uint32_t>, std::optional<uint32_t>, bool) {
  ++epub.writes;
  epub.writtenCount = count;
  // Model failure after the old progress file has been removed.
  epub.canonicalExists = false;
  if (epub.writeSucceeds) epub.canonicalExists = true;
  return epub.writeSucceeds;
}
}

struct Reader {
  Section chapter;
  Section* section = &chapter;
  Epub book;
  Epub* epub = &book;
  bool pageReadFailed = false;
  bool currentPageUnanchoredImage = false;
  bool automaticPageTurnActive = true;
  bool lastSaveWarning = false;
  int currentSpineIndex = 3;
  int currentImageSpineIndex = -1;
  uint8_t legacyProgress[10] = {};
  size_t legacyProgressSize = 0;
  bool legacyRebuildPending = false;
  int lastSavedSpineIndex = -1;
  int lastSavedPage = -1;
  int lastSavedPageCount = -1;
  std::optional<uint32_t> currentPageVisibleOffset = 44;
  std::optional<uint32_t> lastSavedVisibleTextOffset;
  std::optional<uint32_t> currentPageImagePosition;
  std::optional<uint32_t> lastSavedImagePosition;
  bool saveProgress(int spineIndex, int currentPage, int pageCount);
  void repaint() {
""" + decision + r"""
    lastSaveWarning = progressSaveFailed;
  }
};

""" + save_method + r"""

int main() {
  Reader ambiguous;
  ambiguous.legacyProgressSize = 10;
  ambiguous.legacyProgress[0] = ambiguous.currentSpineIndex;
  ambiguous.legacyProgress[2] = ambiguous.chapter.currentPage;
  ambiguous.currentPageUnanchoredImage = true;
  assert(ambiguous.saveProgress(ambiguous.currentSpineIndex, ambiguous.chapter.currentPage, 100));
  assert(ambiguous.book.writes == 0 && ambiguous.legacyProgressSize == 10);
  ++ambiguous.chapter.currentPage;
  assert(!ambiguous.saveProgress(ambiguous.currentSpineIndex, ambiguous.chapter.currentPage, 100));
  assert(ambiguous.book.writes == 0 && ambiguous.legacyProgress[2] == 2);
  Reader reader;
  reader.repaint();
  assert(reader.book.writes == 1 && reader.book.writtenCount == 100);
  reader.repaint();
  reader.chapter.pageCount = 11;  // Growing watermark, same saved estimate.
  reader.repaint();
  assert(reader.book.writes == 1);

  reader.chapter.estimate = 101;
  reader.repaint();
  assert(reader.book.writes == 2 && reader.book.writtenCount == 101);
  reader.currentPageVisibleOffset = 60;  // Reflow can change only the offset.
  reader.repaint();
  assert(reader.book.writes == 3);
  reader.repaint();
  assert(reader.book.writes == 3);

  ++reader.chapter.currentPage;
  reader.book.writeSucceeds = false;
  reader.repaint();
  reader.repaint();
  assert(reader.book.writes == 5 && reader.lastSavedPage == 2 && !reader.book.canonicalExists);
  assert(reader.lastSaveWarning && !reader.automaticPageTurnActive);
  --reader.chapter.currentPage;  // Return to A after failing to save B.
  reader.book.writeSucceeds = true;
  reader.repaint();
  reader.repaint();
  assert(reader.book.writes == 6 && reader.lastSavedPage == 2 && reader.book.canonicalExists);

  reader.book.writeSucceeds = false;
  assert(!reader.saveProgress(reader.currentSpineIndex, reader.chapter.currentPage, reader.chapter.estimate));
  assert(!reader.book.canonicalExists);
  reader.book.writeSucceeds = true;
  reader.repaint();  // A direct sync write failed at the unchanged page.
  reader.repaint();
  assert(reader.book.writes == 8 && reader.book.canonicalExists);

  ++reader.currentSpineIndex;
  reader.repaint();
  assert(reader.book.writes == 9 && reader.lastSavedSpineIndex == 4);
  reader.pageReadFailed = true;
  assert(!reader.saveProgress(reader.currentSpineIndex, reader.chapter.currentPage + 1, reader.chapter.estimate));
  assert(reader.book.writes == 9 && reader.book.canonicalExists);
  reader.pageReadFailed = false;
  assert(reader.saveProgress(reader.currentSpineIndex, reader.chapter.currentPage + 1, reader.chapter.estimate));
  assert(reader.book.writes == 10);
}
"""

with tempfile.TemporaryDirectory(prefix="epub-progress-saves-") as directory:
    test_source = Path(directory) / "progress_saves.cpp"
    executable = Path(directory) / "progress_saves"
    test_source.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(test_source), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("EPUB progress saves follow displayed position and retry failed writes")
