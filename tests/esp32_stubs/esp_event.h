#ifndef THINGSLINK_ESP32_STUB_ESP_EVENT_H
#define THINGSLINK_ESP32_STUB_ESP_EVENT_H

#include <esp_err.h>

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef const char* esp_event_base_t;
typedef void* esp_event_handler_instance_t;
typedef void (*esp_event_handler_t)(void* event_handler_arg,
                                    esp_event_base_t event_base,
                                    std::int32_t event_id,
                                    void* event_data);

#define ESP_EVENT_ANY_ID (-1)
#define ESP_EVENT_DECLARE_BASE(id) extern esp_event_base_t const id

esp_err_t esp_event_handler_instance_register(esp_event_base_t event_base,
                                              std::int32_t event_id,
                                              esp_event_handler_t event_handler,
                                              void* event_handler_arg,
                                              esp_event_handler_instance_t* instance);

esp_err_t esp_event_handler_instance_unregister(esp_event_base_t event_base,
                                                std::int32_t event_id,
                                                esp_event_handler_instance_t instance);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_ESP_EVENT_H
