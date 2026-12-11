#ifndef THINGSLINK_ESP32_STUB_FREERTOS_SEMPHR_H
#define THINGSLINK_ESP32_STUB_FREERTOS_SEMPHR_H

#include <freertos/FreeRTOS.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void* SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateBinary(void);
void vSemaphoreDelete(SemaphoreHandle_t xSemaphore);
BaseType_t xSemaphoreTake(SemaphoreHandle_t xSemaphore, TickType_t xBlockTime);
BaseType_t xSemaphoreGive(SemaphoreHandle_t xSemaphore);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_FREERTOS_SEMPHR_H
