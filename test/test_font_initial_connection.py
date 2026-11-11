"""Exercise the production font retry and error-screen callbacks on a fake network."""

import os
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "src/activities/settings/FontDownloadActivity.cpp").read_text()


def function(signature):
    return signature + source.split(signature, 1)[1].split("\n}\n", 1)[0] + "\n}\n"


retry = function("HttpDownloader::DownloadError downloadFontManifest(const char* path)")
complete = function("void FontDownloadActivity::onWifiSelectionComplete(const bool success)")
input_handler = function("bool FontDownloadActivity::handleCustomInput()")
harness = r'''
#include <cassert>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#define FONT_MANIFEST_URL "https://example.test/fonts.json"
#define LOG_DBG(...) ((void)0)
constexpr int WL_CONNECTED = 3;
struct WifiFake { int value = WL_CONNECTED; int status() const { return value; } } WiFi;
struct EspFake { unsigned free = 50000, largest = 25000;
  unsigned getFreeHeap() const { return free; }
  unsigned getMaxAllocHeap() const { return largest; }
} ESP;
int delays = 0;
void delay(int ms) { assert(ms == 500); ++delays; }
uint32_t tick = 0, requestDuration = 0;
uint32_t millis() { return tick; }
struct HttpDownloader {
  enum DownloadError { OK, HTTP_ERROR, FILE_ERROR, ABORTED, UNAUTHORIZED };
  static constexpr unsigned MIN_TLS_FREE_HEAP = 40000, MIN_TLS_MAX_ALLOC = 20000;
  static inline std::vector<DownloadError> answers;
  static inline std::vector<int> statuses;
  static inline int calls = 0, status = 0;
  static DownloadError downloadToFile(const char* url, const char*, std::nullptr_t) {
    assert(std::string(url).rfind("https://", 0) == 0);
    tick += requestDuration;
    status = statuses.at(calls);
    return answers.at(calls++);
  }
  static int lastStatus() { return status; }
};
''' + retry + r'''
struct MappedInputManager {
  enum class Button { Back, Confirm };
  bool back = false, confirm = false, tap = false;
  bool wasReleased(Button b) { return b == Button::Back ? back : confirm; }
  bool wasScreenTapped(int&, int&) { return tap; }
};
struct ActivityResult { bool isCancelled = false; };
struct WifiSelectionActivity { WifiSelectionActivity(int&, MappedInputManager&) {} };
struct Navigation { void reset() {} };
struct FontDownloadActivity;
struct RenderLock { explicit RenderLock(FontDownloadActivity&) {} };
struct FontDownloadActivity {
  enum State { WIFI_SELECTION, LOADING_MANIFEST, GROUP_LIST, FAMILY_LIST, DOWNLOADING, COMPLETE, ERROR };
  State state_ = ERROR;
  MappedInputManager mappedInput;
  int renderer = 0;
  bool manifestLoadFailed_ = false, rowsDirty_ = false, finished = false, wifiStarted = false;
  bool fetchResult = false, groups = false;
  int fetches = 0, downloads = 0, downloadingFamilyIndex_ = 0;
  Navigation groupNav_, nav;
  std::vector<int> families_;
  std::function<void(const ActivityResult&)> callback;
  void finish() { finished = true; }
  void requestUpdateAndWait() {}
  void requestUpdate() {}
  bool fetchAndParseManifest() {
    ++fetches;
    if (fetchResult) families_.push_back(1);
    return fetchResult;
  }
  void clearManifest() { families_.clear(); }
  bool hasGroupScreen() const { return groups; }
  void buildFilteredIndices(int) {}
  void downloadFamily(int&) { ++downloads; }
  void startActivityForResult(std::unique_ptr<WifiSelectionActivity>, std::function<void(const ActivityResult&)> cb) {
    wifiStarted = true; callback = std::move(cb);
  }
  void onWifiSelectionComplete(bool success);
  bool handleCustomInput();
};
''' + complete + input_handler + r'''
void prepare(std::vector<HttpDownloader::DownloadError> results, std::vector<int> statuses) {
  HttpDownloader::answers = std::move(results); HttpDownloader::statuses = std::move(statuses);
  HttpDownloader::calls = 0; delays = 0; WiFi.value = WL_CONNECTED;
  tick = 0; requestDuration = 0;
  ESP.free = 50000; ESP.largest = 25000;
}
int main() {
  using H = HttpDownloader;
  prepare({H::HTTP_ERROR, H::OK}, {0, 200});
  assert(downloadFontManifest("/fonts_manifest.tmp") == H::OK && H::calls == 2 && delays == 1);
  prepare({H::HTTP_ERROR}, {404});
  assert(downloadFontManifest("/fonts_manifest.tmp") == H::HTTP_ERROR && H::calls == 1 && delays == 0);
  prepare({H::FILE_ERROR}, {0});
  assert(downloadFontManifest("/fonts_manifest.tmp") == H::FILE_ERROR && H::calls == 1 && delays == 0);
  prepare({H::HTTP_ERROR}, {0}); WiFi.value = 0;
  assert(downloadFontManifest("/fonts_manifest.tmp") == H::HTTP_ERROR && H::calls == 1 && delays == 0);
  prepare({H::HTTP_ERROR}, {0}); ESP.largest = 10000;
  assert(downloadFontManifest("/fonts_manifest.tmp") == H::HTTP_ERROR && H::calls == 1 && delays == 1);
  prepare({H::HTTP_ERROR, H::HTTP_ERROR}, {0, 0});
  assert(downloadFontManifest("/fonts_manifest.tmp") == H::HTTP_ERROR && H::calls == 2);
  prepare({H::HTTP_ERROR}, {0}); requestDuration = 60000;
  assert(downloadFontManifest("/fonts_manifest.tmp") == H::HTTP_ERROR && H::calls == 1 && delays == 0);
  prepare({H::HTTP_ERROR, H::OK}, {0, 200}); tick = UINT32_MAX - 500; requestDuration = 1000;
  assert(downloadFontManifest("/fonts_manifest.tmp") == H::OK && H::calls == 2);

  FontDownloadActivity back;
  back.onWifiSelectionComplete(true);
  assert(back.state_ == back.ERROR && back.manifestLoadFailed_ && back.families_.empty());
  back.mappedInput.back = true; back.handleCustomInput();
  assert(back.finished && back.state_ == back.ERROR);

  FontDownloadActivity retryOnline;
  retryOnline.onWifiSelectionComplete(true);
  retryOnline.fetchResult = true; retryOnline.mappedInput.confirm = true; WiFi.value = WL_CONNECTED;
  retryOnline.handleCustomInput();
  assert(retryOnline.state_ == retryOnline.FAMILY_LIST && retryOnline.families_.size() == 1 && !retryOnline.manifestLoadFailed_);

  FontDownloadActivity retryOffline;
  retryOffline.onWifiSelectionComplete(true);
  retryOffline.fetchResult = true; retryOffline.mappedInput.confirm = true; WiFi.value = 0;
  retryOffline.handleCustomInput();
  assert(retryOffline.wifiStarted && retryOffline.fetches == 1);
  WiFi.value = WL_CONNECTED; retryOffline.callback(ActivityResult{});
  assert(retryOffline.state_ == retryOffline.FAMILY_LIST && retryOffline.families_.size() == 1);

  FontDownloadActivity downloadError;
  downloadError.state_ = downloadError.ERROR; downloadError.families_.push_back(1);
  downloadError.mappedInput.back = true; downloadError.handleCustomInput();
  assert(downloadError.state_ == downloadError.FAMILY_LIST && !downloadError.finished);
}
'''

with tempfile.TemporaryDirectory(prefix="font-initial-connection-") as directory:
    work = Path(directory)
    (work / "test.cpp").write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", str(work / "test.cpp"),
                    "-o", str(work / "test")], check=True)
    subprocess.run([str(work / "test")], check=True)
print("Font connection retry and error recovery passed")
