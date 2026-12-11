#ifndef THINGSLINK_ESP32_STUB_NETWORK_PROV_SCHEME_BLE_H
#define THINGSLINK_ESP32_STUB_NETWORK_PROV_SCHEME_BLE_H

#include <network_provisioning/manager.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const network_prov_scheme_t network_prov_scheme_ble;

void network_prov_scheme_ble_event_cb_free_btdm(void* user_data,
                                                network_prov_cb_event_t event,
                                                void* event_data);
void network_prov_scheme_ble_event_cb_free_ble(void* user_data,
                                               network_prov_cb_event_t event,
                                               void* event_data);
void network_prov_scheme_ble_event_cb_free_bt(void* user_data,
                                              network_prov_cb_event_t event,
                                              void* event_data);

esp_err_t network_prov_scheme_ble_set_service_uuid(std::uint8_t* uuid128);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_NETWORK_PROV_SCHEME_BLE_H
