#ifndef THINGSLINK_ESP32_STUB_ESP_ERR_H
#define THINGSLINK_ESP32_STUB_ESP_ERR_H

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef int esp_err_t;

#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NVS_BASE 0x1100
#define ESP_ERR_NVS_NOT_FOUND (ESP_ERR_NVS_BASE + 0x02)

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_ESP_ERR_H
