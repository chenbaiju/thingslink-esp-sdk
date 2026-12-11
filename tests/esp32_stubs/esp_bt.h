#ifndef THINGSLINK_ESP32_STUB_ESP_BT_H
#define THINGSLINK_ESP32_STUB_ESP_BT_H

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  ESP_BT_MODE_IDLE = 0x00,
  ESP_BT_MODE_BLE = 0x01,
  ESP_BT_MODE_CLASSIC_BT = 0x02,
  ESP_BT_MODE_BTDM = 0x03
} esp_bt_mode_t;

esp_err_t esp_bt_controller_mem_release(esp_bt_mode_t mode);
esp_err_t esp_bt_mem_release(esp_bt_mode_t mode);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_ESP_BT_H
