#ifndef THINGSLINK_ESP32_STUB_NVS_H
#define THINGSLINK_ESP32_STUB_NVS_H

#include <esp_err.h>

#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef std::uint32_t nvs_handle_t;

typedef enum {
  NVS_READONLY = 0,
  NVS_READWRITE = 1
} nvs_open_mode_t;

esp_err_t nvs_open(const char* namespace_name, nvs_open_mode_t open_mode, nvs_handle_t* out_handle);
esp_err_t nvs_get_blob(nvs_handle_t handle, const char* key, void* out_value, std::size_t* length);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char* key, const void* value, std::size_t length);
esp_err_t nvs_erase_key(nvs_handle_t handle, const char* key);
esp_err_t nvs_commit(nvs_handle_t handle);
void nvs_close(nvs_handle_t handle);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_NVS_H
