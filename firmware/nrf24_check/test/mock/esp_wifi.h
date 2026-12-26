#pragma once
typedef int esp_err_t;
#define ESP_OK 0
inline esp_err_t esp_wifi_set_country_code(const char*, bool) { return ESP_OK; }
