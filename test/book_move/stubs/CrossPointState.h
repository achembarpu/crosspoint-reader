#pragma once
#include <ArduinoJson.h>
#include <HalStorage.h>
struct CrossPointState {
  std::string openEpubPath;
  bool failSave = false;
  static const char* getFilePath() { return "/.crosspoint/state.json"; }
  void toJson(JsonDocument& doc) const { doc.text = openEpubPath; }
  bool saveToFile() const {
    if (failSave) return false;
    fake::add(getFilePath(), openEpubPath);
    return true;
  }
};
inline CrossPointState fakeState;
#define APP_STATE fakeState
