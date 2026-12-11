#ifndef THINGSLINK_ESP32_STUB_WIFI_PROV_SCHEME_BLE_H
#define THINGSLINK_ESP32_STUB_WIFI_PROV_SCHEME_BLE_H

#include <wifi_provisioning/manager.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const wifi_prov_scheme_t wifi_prov_scheme_ble;

void wifi_prov_scheme_ble_event_cb_free_btdm(void* user_data,
                                             wifi_prov_cb_event_t event,
                                             void* event_data);
void wifi_prov_scheme_ble_event_cb_free_ble(void* user_data,
                                            wifi_prov_cb_event_t event,
                                            void* event_data);
void wifi_prov_scheme_ble_event_cb_free_bt(void* user_data,
                                           wifi_prov_cb_event_t event,
                                           void* event_data);

esp_err_t wifi_prov_scheme_ble_set_service_uuid(std::uint8_t* uuid128);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_WIFI_PROV_SCHEME_BLE_H
