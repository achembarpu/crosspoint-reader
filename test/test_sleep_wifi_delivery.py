"""Exercise the real sleep-event delivery function with a simulated Wi-Fi boundary."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/main.cpp").read_text()
method = "static void deliverSleepPluginEvents(const bool allowNetwork) {" + source.split(
    "static void deliverSleepPluginEvents(const bool allowNetwork) {", 1)[1].split("\n}\n", 1)[0] + "\n}\n"
harness = r'''
#include <cassert>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>
#define LOG_DBG(...) ((void)0)
struct WifiCredential { std::string ssid, password; };
struct Store {
  std::vector<WifiCredential> credentials;
  std::string last;
  int loads = 0, indexed = 0;
  void loadFromFile() { ++loads; }
  std::string getLastConnectedSsid() const { return last; }
  size_t getCredentialCount() const { return credentials.size(); }
  std::optional<WifiCredential> findCredential(const std::string& ssid) const {
    for (const auto& entry : credentials) if (entry.ssid == ssid) return entry;
    return std::nullopt;
  }
  std::optional<WifiCredential> getCredentialAt(size_t index) {
    ++indexed;
    return index < credentials.size() ? std::optional{credentials[index]} : std::nullopt;
  }
} WIFI_STORE;
struct ScreenshotInfo {
  enum class ReaderType { None, Epub };
  ReaderType readerType = ReaderType::None;
  int progressPercent = 0, endProgressPercent = 0;
};
struct TestActivityManager {
  int preparations = 0;
  void prepareForSleep() { ++preparations; }
  ScreenshotInfo getScreenshotInfo() const { return {}; }
} activityManager;
struct { std::string openEpubPath; } APP_STATE;
int renderer = 0;
namespace pluginevents {
struct Var { const char* name; const char* value; };
enum class Event { SleepEnter };
bool wants = true;
int emitted = 0, drained = 0;
void emit(Event, Var*, size_t) { ++emitted; }
bool wantsConnectAny() { return wants; }
void drain(int*) { ++drained; }
}
struct { int percent = 100; int getBatteryPercentage() const { return percent; } } powerManager;
constexpr int STR_CONNECTING_SAVED_WIFI = 0;
const char* tr(int) { return "Connecting"; }
struct { void drawPopup(int&, const char*) {} } GUI;
enum class WifiConnectionOutcome { Pending, Connected, Failed };
namespace wifi {
bool ready = false;
int starts = 0, polls = 0, cancelled = 0;
std::string selected, password;
uint32_t timeout = 0;
WifiConnectionOutcome final = WifiConnectionOutcome::Connected;
bool isReady() { return ready; }
struct Join {
  void start(const char* ssid, const char* secret) { ++starts; selected = ssid; password = secret; }
  WifiConnectionOutcome poll(const char* ssid, uint32_t limit) {
    assert(selected == ssid);
    timeout = limit;
    return ++polls == 1 ? WifiConnectionOutcome::Pending : final;
  }
};
void cancelJoin() { ++cancelled; }
}
namespace trustedtime { int calls = 0; void startSync() { ++calls; } }
int delays = 0;
void delay(int ms) { assert(ms == 100); ++delays; }
''' + method + r'''
void reset() {
  WIFI_STORE = {};
  activityManager = {};
  pluginevents::wants = true; pluginevents::emitted = pluginevents::drained = 0;
  powerManager.percent = 100;
  wifi::ready = false; wifi::starts = wifi::polls = wifi::cancelled = 0;
  wifi::selected.clear(); wifi::password.clear(); wifi::timeout = 0;
  wifi::final = WifiConnectionOutcome::Connected;
  trustedtime::calls = delays = 0;
}
void checkNoJoin() {
  assert(wifi::starts == 0 && WIFI_STORE.loads == 0 && pluginevents::drained == 0);
  assert(activityManager.preparations == 1 && pluginevents::emitted == 1);
}
int main() {
  reset(); wifi::ready = true; deliverSleepPluginEvents(false); checkNoJoin(); // BLE stop failed
  reset(); pluginevents::wants = false; deliverSleepPluginEvents(true); checkNoJoin();
  reset(); powerManager.percent = 19; deliverSleepPluginEvents(true); checkNoJoin();
  reset(); wifi::ready = true; deliverSleepPluginEvents(true);
  assert(pluginevents::drained == 1 && wifi::starts == 0 && WIFI_STORE.loads == 0);
  for (const auto& last : {std::string(), std::string("stale")}) {
    reset(); WIFI_STORE.credentials = {{"only", "secret"}}; WIFI_STORE.last = last;
    deliverSleepPluginEvents(true);
    assert(wifi::starts == 1 && wifi::selected == "only" && wifi::password == "secret");
    assert(WIFI_STORE.indexed == 1 && wifi::timeout == 10000 && delays == 1);
    assert(pluginevents::drained == 1 && trustedtime::calls == 1 && wifi::cancelled == 0);
  }
  reset(); powerManager.percent = 20; WIFI_STORE.credentials = {{"only", "secret"}};
  deliverSleepPluginEvents(true);
  assert(wifi::starts == 1 && pluginevents::drained == 1);
  reset(); WIFI_STORE.credentials = {{"one", "a"}, {"preferred", "b"}}; WIFI_STORE.last = "preferred";
  deliverSleepPluginEvents(true);
  assert(wifi::selected == "preferred" && WIFI_STORE.indexed == 0 && pluginevents::drained == 1);
  reset(); WIFI_STORE.credentials = {{"one", "a"}, {"two", "b"}}; WIFI_STORE.last = "missing";
  deliverSleepPluginEvents(true);
  assert(WIFI_STORE.loads == 1 && WIFI_STORE.indexed == 0 && wifi::starts == 0);
  reset(); deliverSleepPluginEvents(true);
  assert(WIFI_STORE.loads == 1 && WIFI_STORE.indexed == 0 && wifi::starts == 0);
  reset(); WIFI_STORE.credentials = {{"only", "secret"}}; wifi::final = WifiConnectionOutcome::Failed;
  deliverSleepPluginEvents(true);
  assert(wifi::starts == 1 && wifi::cancelled == 1 && pluginevents::drained == 0 && trustedtime::calls == 0);
}
'''
with tempfile.TemporaryDirectory(prefix="sleep-wifi-delivery-") as temp:
    cpp = Path(temp) / "delivery.cpp"
    exe = Path(temp) / "delivery"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp),
                    "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("Sleep event Wi-Fi delivery checks passed")
