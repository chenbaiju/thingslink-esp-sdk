#ifndef THINGSLINK_ESP32_STUB_ESP_WIFI_TYPES_H
#define THINGSLINK_ESP32_STUB_ESP_WIFI_TYPES_H

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  std::uint8_t ssid[32];
  std::uint8_t password[64];
} wifi_sta_config_t;

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_ESP_WIFI_TYPES_H
