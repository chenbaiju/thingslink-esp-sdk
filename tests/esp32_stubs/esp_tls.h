#ifndef THINGSLINK_ESP32_STUB_ESP_TLS_H
#define THINGSLINK_ESP32_STUB_ESP_TLS_H

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ESP_ERR_ESP_TLS_BASE 0x8000
#define ESP_ERR_MBEDTLS_CERT_PARTLY_OK (ESP_ERR_ESP_TLS_BASE + 0x10)
#define ESP_ERR_MBEDTLS_X509_CRT_PARSE_FAILED (ESP_ERR_ESP_TLS_BASE + 0x13)

typedef struct esp_tls_last_error {
  esp_err_t last_error;
  int esp_tls_error_code;
  int esp_tls_flags;
} esp_tls_last_error_t;

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_ESP_TLS_H
