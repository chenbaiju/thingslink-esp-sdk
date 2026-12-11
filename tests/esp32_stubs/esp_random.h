#ifndef THINGSLINK_ESP32_STUB_ESP_RANDOM_H
#define THINGSLINK_ESP32_STUB_ESP_RANDOM_H

#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

std::uint32_t esp_random(void);
void esp_fill_random(void* buf, std::size_t len);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_ESP_RANDOM_H
