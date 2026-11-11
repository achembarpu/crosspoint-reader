"""Exercise the production Wi-Fi scan-result consumer with an invalidating fake SDK."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/network/WifiSelectionActivity.cpp").read_text()
signature = "void WifiSelectionActivity::processWifiScanResults()"
method = signature + source.split(signature, 1)[1].split("\n}\n", 1)[0] + "\n}\n"

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

constexpr int WIFI_SCAN_RUNNING = -1;
constexpr int WIFI_SCAN_FAILED = -2;
constexpr int WIFI_AUTH_OPEN = 0;
size_t strlcpy(char* dst, const char* src, size_t n) {
  const auto len = std::strlen(src);
  if (n) { std::strncpy(dst, src, n - 1); dst[n - 1] = '\0'; }
  return len;
}
struct FakeNetwork { std::string ssid; int rssi; int encryption; };
struct WifiFake {
  int status = 0;
  bool deleted = false;
  std::vector<FakeNetwork> records;
  int scanComplete() { return status; }
  std::string SSID(int i) { assert(!deleted); return records.at(i).ssid; }
  int RSSI(int i) { assert(!deleted); return records.at(i).rssi; }
  int encryptionType(int i) { assert(!deleted); return records.at(i).encryption; }
  void scanDelete() { assert(!deleted); deleted = true; records.clear(); }
} WiFi;
struct CredentialFake {
  bool hasSavedCredential(const std::string& ssid) { return ssid == "Saved"; }
} WIFI_STORE;
struct WifiNetworkInfo {
  std::string ssid;
  int32_t rssi;
  bool isEncrypted;
  bool hasSavedPassword;
  bool isHiddenPlaceholder = false;
};
enum class WifiSelectionState { SCANNING, NETWORK_LIST };
struct WifiSelectionActivity {
  std::vector<WifiNetworkInfo> networks;
  size_t realNetworkCount = 0, selectedNetworkIndex = 0;
  bool autoConnecting = false, manualNetworkListRequested = false;
  bool rowsBuilt = false, autoTried = false, autoSucceeds = false;
  WifiSelectionState state = WifiSelectionState::SCANNING;
  void processWifiScanResults();
  void appendHiddenNetworkEntry() { networks.push_back({"", 0, true, false, true}); }
  void rebuildNetworkRowItems() {
    // scanDelete destroys the SDK strings: all rows must own their own labels.
    if (WiFi.status >= 0) assert(WiFi.deleted && WiFi.records.empty());
    for (const auto& n : networks) if (!n.isHiddenPlaceholder) assert(!n.ssid.empty());
    rowsBuilt = true;
  }
  bool tryNextSavedNetworkFromScan() {
    assert(WiFi.deleted);
    autoTried = true;
    return autoSucceeds;
  }
  void requestUpdate() {}
};
""" + method + r"""
int main() {
  {
    WiFi = {};
    WiFi.records = {{"HiddenDuplicate", -90, 1}, {"Saved", -80, 1},
                    {"HiddenDuplicate", -40, 0}, {"", -30, 0}, {"Open", -50, 0}};
    WiFi.status = static_cast<int>(WiFi.records.size());
    WifiSelectionActivity a;
    a.processWifiScanResults();
    assert(WiFi.deleted && a.rowsBuilt && a.realNetworkCount == 3 && a.networks.size() == 4);
    assert(a.networks[0].ssid == "Saved" && a.networks[0].hasSavedPassword);
    assert(a.networks[1].ssid == "HiddenDuplicate" && a.networks[1].rssi == -40 && !a.networks[1].isEncrypted);
    assert(a.networks[2].ssid == "Open" && a.networks.back().isHiddenPlaceholder);
  }
  {
    WiFi = {}; WifiSelectionActivity a;
    a.processWifiScanResults();
    assert(WiFi.deleted && a.rowsBuilt && a.realNetworkCount == 0 && a.networks.size() == 1);
  }
  {
    WiFi = {}; WiFi.status = WIFI_SCAN_FAILED; WifiSelectionActivity a;
    a.processWifiScanResults();
    assert(!WiFi.deleted && a.rowsBuilt && a.networks.size() == 1 && a.state == WifiSelectionState::NETWORK_LIST);
  }
  {
    WiFi = {}; WiFi.status = WIFI_SCAN_RUNNING; WifiSelectionActivity a;
    a.processWifiScanResults();
    assert(!WiFi.deleted && !a.rowsBuilt && a.state == WifiSelectionState::SCANNING);
  }
  {
    WiFi = {}; WiFi.records = {{"Saved", -50, 1}}; WiFi.status = 1;
    WifiSelectionActivity a; a.autoConnecting = true; a.autoSucceeds = true;
    a.processWifiScanResults();
    assert(WiFi.deleted && a.autoTried && a.networks[0].ssid == "Saved");
  }
}
"""

with tempfile.TemporaryDirectory(prefix="wifi-scan-test-") as directory:
    work = Path(directory)
    (work / "test.cpp").write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", str(work / "test.cpp"),
                    "-o", str(work / "test")], check=True)
    subprocess.run([str(work / "test")], check=True)
print("Wi-Fi scan ownership, deduplication and auto-connect tests passed")
