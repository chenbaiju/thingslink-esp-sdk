#ifndef THINGSLINK_ESP32_STUB_PROTOCOMM_H
#define THINGSLINK_ESP32_STUB_PROTOCOMM_H

#include <esp_err.h>

#include <cstdint>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct protocomm protocomm_t;

typedef esp_err_t (*protocomm_req_handler_t)(
    std::uint32_t session_id,
    const std::uint8_t* inbuf,
    ssize_t inlen,
    std::uint8_t** outbuf,
    ssize_t* outlen,
    void* priv_data);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_PROTOCOMM_H
