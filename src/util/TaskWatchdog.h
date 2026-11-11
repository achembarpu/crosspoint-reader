#pragma once

#include <Arduino.h>
#include <esp_err.h>
#include <esp_task_wdt.h>
#include <freertos/task.h>

#include <cstdint>

inline void resetTaskWatchdogIfSubscribed() {
  if (esp_task_wdt_status(nullptr) == ESP_OK) {
    esp_task_wdt_reset();
  }
}

class TaskWatchdogYield {
 public:
  TaskWatchdogYield() : watched(esp_task_wdt_status(nullptr) == ESP_OK), lastYield(millis()) {}

  void tick() {
    const uint32_t now = millis();
    if (now - lastYield < 100) return;
    if (watched) esp_task_wdt_reset();
    vTaskDelay(1);
    lastYield = millis();
  }

 private:
  const bool watched;
  uint32_t lastYield;
};
