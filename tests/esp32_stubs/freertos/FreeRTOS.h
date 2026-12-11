#ifndef THINGSLINK_ESP32_STUB_FREERTOS_H
#define THINGSLINK_ESP32_STUB_FREERTOS_H

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef std::uint32_t TickType_t;
typedef int BaseType_t;

#define pdFALSE ((BaseType_t)0)
#define pdTRUE ((BaseType_t)1)
#define portMAX_DELAY ((TickType_t)0xFFFFFFFFUL)
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_FREERTOS_H
