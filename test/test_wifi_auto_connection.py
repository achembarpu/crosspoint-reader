"""Exercise Wi-Fi auto-join fallback and interruption with production code."""

import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "src/activities/network/WifiSelectionActivity.cpp").read_text()


def method(signature):
    return signature + source.split(signature, 1)[1].split("\n}\n", 1)[0] + "\n}\n"


loop_start = "void WifiSelectionActivity::loop()"
loop = loop_start + source.split(loop_start, 1)[1].split("  // Reached once the hidden-network", 1)[0] + "}\n"
code = r'''
#include "WifiConnectionStatus.h"
#include <algorithm>
#include <cassert>
#include <optional>
#include <string>
#include <vector>
#define LOG_DBG(...) ((void)0)
struct WifiCredential { std::string ssid, password; };
struct WifiNetworkInfo { std::string ssid; bool hasSavedPassword; };
struct Store {
  std::vector<WifiCredential> credentials;
  std::optional<WifiCredential> findCredential(const std::string& ssid) {
    for (auto& c : credentials) if (c.ssid == ssid) return c;
    return {};
  }
} WIFI_STORE;
struct Wifi { void disconnect() {} void scanDelete() {} } WiFi;
struct MappedInputManager {
  enum class Button { Back, Confirm };
  bool back = false, confirm = false, tap = false;
  bool wasPressed(Button b) const { return b == Button::Back ? back : confirm; }
  bool wasScreenTapped(int&, int&) const { return tap; }
};
enum class WifiSelectionState { SCANNING, NETWORK_LIST, CONNECTING, AUTO_CONNECTING };
struct WifiSelectionActivity {
  WifiSelectionState state = WifiSelectionState::SCANNING;
  MappedInputManager mappedInput;
  std::vector<std::string> autoAttemptedSsids;
  std::vector<WifiNetworkInfo> networks;
  std::string selectedSSID, enteredPassword;
  bool selectedRequiresPassword = false, usedSavedPassword = false, autoConnecting = true;
  bool manualNetworkListRequested = false;
  int selectedNetworkIndex = 0, scanCalls = 0, connectionChecks = 0, tries = 0;
  bool hasAttemptedAutoSsid(const std::string& ssid) const {
    return std::find(autoAttemptedSsids.begin(), autoAttemptedSsids.end(), ssid) != autoAttemptedSsids.end();
  }
  void attemptConnection() { ++tries; state = WifiSelectionState::AUTO_CONNECTING; }
  void requestUpdate() {}
  void onComplete(bool) {}
  void startWifiScan(bool automatic) { state = WifiSelectionState::SCANNING; autoConnecting = automatic; }
  void processWifiScanResults() { ++scanCalls; }
  void checkConnectionStatus() { ++connectionChecks; }
  bool tryAutoConnectCredential(const WifiCredential&);
  bool tryNextSavedNetworkFromScan();
  void handleAutoConnectFailure();
  void showNetworkListFromAutoConnect();
  void loop();
};
''' + method("bool WifiSelectionActivity::tryAutoConnectCredential(const WifiCredential& cred)") + method(
    "bool WifiSelectionActivity::tryNextSavedNetworkFromScan()") + method(
    "void WifiSelectionActivity::handleAutoConnectFailure()") + method(
    "void WifiSelectionActivity::showNetworkListFromAutoConnect()") + loop + r'''
int main() {
  WIFI_STORE.credentials = {{"a", "password"}, {"b", "password"}, {"c", "password"}};
  WifiSelectionActivity joins;
  joins.networks = {{"a", true}, {"b", true}, {"c", true}};
  assert(joins.tryAutoConnectCredential(WIFI_STORE.credentials[0]));
  assert(joins.tryNextSavedNetworkFromScan() && joins.selectedSSID == "b");
  assert(joins.tryNextSavedNetworkFromScan() && joins.selectedSSID == "c");
  assert(!joins.tryNextSavedNetworkFromScan() && joins.tries == 3);

  WifiSelectionActivity retry;
  assert(retry.tryAutoConnectCredential(WIFI_STORE.credentials[0]));
  retry.handleAutoConnectFailure();
  assert(retry.state == WifiSelectionState::SCANNING && retry.autoAttemptedSsids.empty());
  retry.networks = {{"a", true}, {"b", true}, {"c", true}};
  assert(retry.tryNextSavedNetworkFromScan() && retry.selectedSSID == "a");
  retry.handleAutoConnectFailure();
  assert(retry.selectedSSID == "b");
  retry.handleAutoConnectFailure();
  assert(retry.selectedSSID == "c");
  retry.handleAutoConnectFailure();
  assert(retry.state == WifiSelectionState::NETWORK_LIST && retry.tries == 4);

  WifiSelectionActivity scan;
  scan.mappedInput.tap = true; scan.loop();
  assert(!scan.autoConnecting && scan.manualNetworkListRequested && scan.scanCalls == 0);
  scan.mappedInput.tap = false; scan.loop();
  assert(scan.scanCalls == 1);

  WifiSelectionActivity joining;
  joining.state = WifiSelectionState::AUTO_CONNECTING; joining.networks = {{"a", true}};
  joining.mappedInput.tap = true; joining.loop();
  assert(joining.state == WifiSelectionState::NETWORK_LIST && joining.connectionChecks == 0);

  WifiSelectionActivity noList;
  noList.state = WifiSelectionState::AUTO_CONNECTING;
  noList.mappedInput.tap = true; noList.loop();
  assert(noList.state == WifiSelectionState::SCANNING && !noList.autoConnecting && noList.manualNetworkListRequested);
}
'''

with tempfile.TemporaryDirectory(prefix="wifi-auto-connection-") as directory:
    work = Path(directory)
    (work / "test.cpp").write_text(code)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-I", str(root / "test/wifi_connection"),
                    "-I", str(root / "src/activities/network"), str(work / "test.cpp"), "-o", str(work / "test")],
                   check=True)
    subprocess.run([str(work / "test")], check=True)
print("Wi-Fi auto-join fallback and touch interruption passed")
