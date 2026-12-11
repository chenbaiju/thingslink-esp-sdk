#ifndef THINGSLINK_ESP32_STUB_ESP_MAC_H
#define THINGSLINK_ESP32_STUB_ESP_MAC_H

#include <esp_err.h>

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t esp_efuse_mac_get_default(std::uint8_t* mac);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_ESP_MAC_H
