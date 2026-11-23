#include "Activity.h"

#include <Memory.h>
#include <WiFi.h>

#include "ActivityManager.h"
#include "network/WifiSelectionActivity.h"

void Activity::onEnter() { LOG_DBG("ACT", "Entering activity: %s", name.c_str()); }

void Activity::onExit() { LOG_DBG("ACT", "Exiting activity: %s", name.c_str()); }

void Activity::requestUpdate(bool immediate) { activityManager.requestUpdate(immediate); }

void Activity::requestUpdateAndWait() { activityManager.requestUpdateAndWait(); }

void Activity::onGoHome(HomeMenuItem item) { activityManager.goHome(item); }

void Activity::onSelectBook(const std::string& path) { activityManager.goToReader(path); }

void Activity::startActivityForResult(std::unique_ptr<Activity>&& activity, ActivityResultHandler resultHandler) {
  this->resultHandler = std::move(resultHandler);
  activityManager.pushActivity(std::move(activity));
}

void Activity::setResult(ActivityResult&& result) { this->result = std::move(result); }

void Activity::finish() { activityManager.popActivity(); }

void Activity::connectToWifi(std::function<void(const WifiResult&)> handler, const WifiRequest request) {
  if (request == WifiRequest::Connect && wifi::isReady()) {
    wifiSession.acquire();
    handler({WifiResult::Status::Connected, WiFi.SSID().c_str(), WiFi.localIP().toString().c_str()});
    requestUpdate();
    return;
  }

  auto picker = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput, request == WifiRequest::Connect);
  if (!picker) {
    LOG_ERR("WIFI", "Unable to allocate network selection");
    WifiResult failure;
    failure.status = WifiResult::Status::OutOfMemory;
    handler(failure);
    requestUpdate();
    return;
  }

  wifiSession.acquire();
  startActivityForResult(std::move(picker), [this, handler = std::move(handler)](const ActivityResult& result) {
    const auto* connection = std::get_if<WifiResult>(&result.data);
    if (!result.isCancelled && connection && wifi::isReady()) {
      handler(*connection);
    } else {
      releaseWifi();
      handler(WifiResult{});
    }
  });
}
