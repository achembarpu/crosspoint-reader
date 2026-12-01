"""Exercise the reader's actual position mapping and sync guard on failed reads."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "src/activities/reader/EpubReaderActivity.cpp").read_text()
signature = "CrossPointPosition EpubReaderActivity::getCurrentPosition() const {"
start = source.index(signature)
end = source.index("\n}\n", start) + len("\n}")
method = source[start:end].replace("EpubReaderActivity::", "Reader::")
launch_start = source.index("  CrossPointPosition localPos = getCurrentPosition();", source.index("bool EpubReaderActivity::launchKOReaderSync()"))
launch_end = source.index("  SavedProgressPosition localKoPos;", launch_start)
launch_guard = source[launch_start:launch_end]
popup_start = source.index("    GUI.drawPopup(renderer,", source.index("const auto showPendingSyncSaveError"))
popup_end = source.index("\n", popup_start)
popup = source[popup_start:popup_end]
bookmark_start = source.index("  const CrossPointPosition position = getCurrentPosition();", source.index("void EpubReaderActivity::addBookmark()"))
bookmark_end = source.index("  SavedProgressPosition progress =", bookmark_start)
bookmark_guard = source[bookmark_start:bookmark_end]
harness = r'''
#include <SyncPositionGuard.h>
#include <cassert>
#include <optional>
#include <string>
#define LOG_ERR(...)
enum class StrId { STR_READING_PROGRESS_UNAVAILABLE, STR_SAVE_PROGRESS_FAILED };
const char* translate(StrId id) { return id == StrId::STR_READING_PROGRESS_UNAVAILABLE ? "unavailable" : "save failed"; }
#define tr(id) translate(StrId::id)
struct Gui { const char* message = nullptr; void drawPopup(int, const char* value) { message = value; } } GUI;
struct Section {
  int currentPage = 2, pageCount = 10;
  bool paragraphFails = false, offsetFails = false;
  int estimatedTotalPages() const { return 10; }
  std::optional<uint16_t> getParagraphIndexForPage(uint16_t, bool* failed) const {
    *failed = paragraphFails;
    return paragraphFails ? std::nullopt : std::optional<uint16_t>(3);
  }
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t, bool* failed) const {
    *failed = offsetFails;
    return offsetFails ? std::nullopt : std::optional<uint32_t>(22);
  }
};
struct Reader {
  Section* section;
  int currentSpineIndex = 0, nextPageNumber = 0, cachedChapterTotalPageCount = 0;
  int currentImageSpineIndex = -1, cachedSpineIndex = -1;
  bool currentPageUnanchoredImage = false, cachedUnanchoredImage = false;
  std::optional<int> currentPageImagePosition, cachedImagePosition;
  bool pendingSyncPositionUnavailable = false, bookmarkUnavailable = false;
  int renderer = 0;
  int updates = 0, writes = 0;
  void requestUpdate() { ++updates; }
  CrossPointPosition getCurrentPosition() const;
  void popup(bool positionUnavailable) {
''' + popup + r'''
  }
  void toggleBookmark() {
''' + bookmark_guard + r'''    ++writes;
  }
  bool startSync() {
''' + launch_guard + r'''    ++writes;
    return true;
  }
};
''' + method + r'''
int main() {
  Section section;
  Reader reader{&section};
  auto position = reader.getCurrentPosition();
  assert(!position.mappingUnavailable && position.hasVisibleTextOffset && position.hasParagraphIndex);
  assert(canUseSyncPosition(position, sectionCache::LoadResult::Loaded));
  section.paragraphFails = true;
  position = reader.getCurrentPosition();
  assert(position.mappingUnavailable && position.hasVisibleTextOffset);
  assert(!canUseSyncPosition(position, sectionCache::LoadResult::Loaded));
  section.paragraphFails = false; section.offsetFails = true;
  position = reader.getCurrentPosition();
  assert(position.mappingUnavailable && !position.hasVisibleTextOffset);
  assert(!canUseSyncPosition(position, sectionCache::LoadResult::Loaded));
  assert(!canUseSyncPosition(position, sectionCache::LoadResult::Rebuild));
  assert(reader.startSync() && reader.pendingSyncPositionUnavailable && reader.updates == 1 && reader.writes == 0);
  reader.toggleBookmark(); assert(reader.bookmarkUnavailable && reader.writes == 0);
  reader.popup(true); assert(std::string(GUI.message) == "unavailable");
  reader.popup(false); assert(std::string(GUI.message) == "save failed");
  section.offsetFails = false;
  assert(reader.startSync() && reader.writes == 1);
  reader.toggleBookmark(); assert(reader.writes == 2);
}
'''
with tempfile.TemporaryDirectory(prefix="sync-position-failure-") as directory:
    cpp = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-I", str(root / "lib/KOReaderSync"),
                    "-I", str(root / "lib/Epub"), str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("Reader position read failures reject sync writes")
