#ifndef THINGSLINK_ESP32_STUB_NETWORK_PROV_MANAGER_H
#define THINGSLINK_ESP32_STUB_NETWORK_PROV_MANAGER_H

#include <esp_err.h>
#include <esp_event.h>
#include <esp_wifi_types.h>
#include <protocomm.h>

#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(NETWORK_PROV_EVENT);

typedef enum {
  NETWORK_PROV_INIT = 0,
  NETWORK_PROV_START,
  NETWORK_PROV_WIFI_CRED_RECV,
  NETWORK_PROV_WIFI_CRED_FAIL,
  NETWORK_PROV_WIFI_CRED_SUCCESS,
  NETWORK_PROV_END,
  NETWORK_PROV_DEINIT
} network_prov_cb_event_t;

typedef enum {
  NETWORK_PROV_WIFI_STA_AUTH_ERROR = 0,
  NETWORK_PROV_WIFI_STA_AP_NOT_FOUND
} network_prov_wifi_sta_fail_reason_t;

typedef void (*network_prov_cb_func_t)(void* user_data,
                                       network_prov_cb_event_t event,
                                       void* event_data);

typedef struct {
  network_prov_cb_func_t event_cb;
  void* user_data;
} network_prov_event_handler_t;

typedef struct network_prov_scheme {
  esp_err_t (*prov_start)(protocomm_t* pc, void* config);
  esp_err_t (*prov_stop)(protocomm_t* pc);
  void* (*new_config)(void);
  void (*delete_config)(void* config);
  esp_err_t (*set_config_service)(void* config, const char* service_name, const char* service_key);
  esp_err_t (*set_config_endpoint)(void* config, const char* endpoint_name, std::uint16_t uuid);
} network_prov_scheme_t;

typedef struct {
  network_prov_scheme_t scheme;
  network_prov_event_handler_t scheme_event_handler;
  network_prov_event_handler_t app_event_handler;
} network_prov_mgr_config_t;

typedef enum network_prov_security {
  NETWORK_PROV_SECURITY_1 = 1,
  NETWORK_PROV_SECURITY_2 = 2
} network_prov_security_t;

esp_err_t network_prov_mgr_init(network_prov_mgr_config_t config);
void network_prov_mgr_deinit(void);
esp_err_t network_prov_mgr_start_provisioning(network_prov_security_t security,
                                              const void* network_prov_sec_params,
                                              const char* service_name,
                                              const char* service_key);
void network_prov_mgr_stop_provisioning(void);
esp_err_t network_prov_mgr_endpoint_create(const char* ep_name);
esp_err_t network_prov_mgr_endpoint_register(const char* ep_name,
                                             protocomm_req_handler_t handler,
                                             void* user_ctx);
void network_prov_mgr_endpoint_unregister(const char* ep_name);
esp_err_t network_prov_mgr_reset_wifi_sm_state_on_failure(void);
esp_err_t network_prov_mgr_reset_wifi_provisioning(void);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_NETWORK_PROV_MANAGER_H
