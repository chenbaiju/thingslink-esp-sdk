#ifndef THINGSLINK_ESP32_STUB_ESP_CRT_BUNDLE_H
#define THINGSLINK_ESP32_STUB_ESP_CRT_BUNDLE_H

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t esp_crt_bundle_attach(void* conf);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_ESP_CRT_BUNDLE_H
