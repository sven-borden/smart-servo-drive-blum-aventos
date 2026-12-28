#pragma once
#include "WiFi.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_WIFI_NOT_INIT 0x3001
inline esp_err_t esp_wifi_set_country_code(const char*, bool) {
  if (!sim::wifiDriver) return ESP_ERR_WIFI_NOT_INIT;
  sim::countrySet = true;
  return ESP_OK;
}
