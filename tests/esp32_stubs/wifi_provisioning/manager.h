#ifndef THINGSLINK_ESP32_STUB_WIFI_PROV_MANAGER_H
#define THINGSLINK_ESP32_STUB_WIFI_PROV_MANAGER_H

#include <esp_err.h>
#include <esp_event.h>
#include <esp_wifi_types.h>
#include <protocomm.h>

#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(WIFI_PROV_EVENT);

typedef enum {
  WIFI_PROV_INIT = 0,
  WIFI_PROV_START,
  WIFI_PROV_CRED_RECV,
  WIFI_PROV_CRED_FAIL,
  WIFI_PROV_CRED_SUCCESS,
  WIFI_PROV_END,
  WIFI_PROV_DEINIT
} wifi_prov_cb_event_t;

typedef enum {
  WIFI_PROV_STA_AUTH_ERROR = 0,
  WIFI_PROV_STA_AP_NOT_FOUND
} wifi_prov_sta_fail_reason_t;

typedef void (*wifi_prov_cb_func_t)(void* user_data,
                                    wifi_prov_cb_event_t event,
                                    void* event_data);

typedef struct {
  wifi_prov_cb_func_t event_cb;
  void* user_data;
} wifi_prov_event_handler_t;

typedef struct wifi_prov_scheme {
  esp_err_t (*prov_start)(protocomm_t* pc, void* config);
  esp_err_t (*prov_stop)(protocomm_t* pc);
  void* (*new_config)(void);
  void (*delete_config)(void* config);
  esp_err_t (*set_config_service)(void* config, const char* service_name, const char* service_key);
  esp_err_t (*set_config_endpoint)(void* config, const char* endpoint_name, std::uint16_t uuid);
} wifi_prov_scheme_t;

typedef struct {
  wifi_prov_scheme_t scheme;
  wifi_prov_event_handler_t scheme_event_handler;
  wifi_prov_event_handler_t app_event_handler;
} wifi_prov_mgr_config_t;

typedef enum wifi_prov_security {
  WIFI_PROV_SECURITY_1 = 1,
  WIFI_PROV_SECURITY_2 = 2
} wifi_prov_security_t;

esp_err_t wifi_prov_mgr_init(wifi_prov_mgr_config_t config);
void wifi_prov_mgr_deinit(void);
esp_err_t wifi_prov_mgr_start_provisioning(wifi_prov_security_t security,
                                           const void* wifi_prov_sec_params,
                                           const char* service_name,
                                           const char* service_key);
void wifi_prov_mgr_stop_provisioning(void);
esp_err_t wifi_prov_mgr_endpoint_create(const char* ep_name);
esp_err_t wifi_prov_mgr_endpoint_register(const char* ep_name,
                                          protocomm_req_handler_t handler,
                                          void* user_ctx);
void wifi_prov_mgr_endpoint_unregister(const char* ep_name);
esp_err_t wifi_prov_mgr_reset_sm_state_on_failure(void);
esp_err_t wifi_prov_mgr_reset_provisioning(void);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_WIFI_PROV_MANAGER_H
