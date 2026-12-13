#ifndef THINGSLINK_ESP32_STUB_MQTT_CLIENT_H
#define THINGSLINK_ESP32_STUB_MQTT_CLIENT_H

#include <esp_err.h>
#include <esp_idf_version.h>

#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef const char* esp_event_base_t;
typedef void (*esp_event_handler_t)(void* event_handler_arg,
                                    esp_event_base_t event_base,
                                    std::int32_t event_id,
                                    void* event_data);

typedef struct esp_mqtt_client* esp_mqtt_client_handle_t;

typedef enum {
  MQTT_EVENT_ANY = -1,
  MQTT_EVENT_ERROR = 0,
  MQTT_EVENT_CONNECTED,
  MQTT_EVENT_DISCONNECTED,
  MQTT_EVENT_SUBSCRIBED,
  MQTT_EVENT_UNSUBSCRIBED,
  MQTT_EVENT_PUBLISHED,
  MQTT_EVENT_DATA,
  MQTT_EVENT_BEFORE_CONNECT
} esp_mqtt_event_id_t;

typedef enum {
  MQTT_TRANSPORT_UNKNOWN = 0,
  MQTT_TRANSPORT_OVER_TCP,
  MQTT_TRANSPORT_OVER_SSL,
  MQTT_TRANSPORT_OVER_WS,
  MQTT_TRANSPORT_OVER_WSS
} esp_mqtt_transport_t;

typedef enum {
  MQTT_PROTOCOL_UNDEFINED = 0,
  MQTT_PROTOCOL_V_3_1,
  MQTT_PROTOCOL_V_3_1_1,
  MQTT_PROTOCOL_V_5
} esp_mqtt_protocol_ver_t;

typedef enum {
  MQTT_ERROR_TYPE_NONE = 0,
  MQTT_ERROR_TYPE_TCP_TRANSPORT,
  MQTT_ERROR_TYPE_CONNECTION_REFUSED,
  MQTT_ERROR_TYPE_SUBSCRIBE_FAILED
} esp_mqtt_error_type_t;

typedef enum {
  MQTT_CONNECTION_ACCEPTED = 0,
  MQTT_CONNECTION_REFUSE_PROTOCOL = 1,
  MQTT_CONNECTION_REFUSE_ID_REJECTED = 2,
  MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE = 3,
  MQTT_CONNECTION_REFUSE_BAD_USERNAME = 4,
  MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED = 5
} esp_mqtt_connect_return_code_t;

typedef struct {
  esp_err_t esp_tls_last_esp_err;
  int esp_tls_stack_err;
  int esp_tls_cert_verify_flags;
  esp_mqtt_error_type_t error_type;
  esp_mqtt_connect_return_code_t connect_return_code;
  int esp_transport_sock_errno;
} esp_mqtt_error_codes_t;

typedef struct {
  esp_mqtt_event_id_t event_id;
  esp_mqtt_client_handle_t client;
  char* data;
  int data_len;
  int total_data_len;
  int current_data_offset;
  char* topic;
  int topic_len;
  int msg_id;
  int session_present;
  esp_mqtt_error_codes_t* error_handle;
  bool retain;
  int qos;
  bool dup;
} esp_mqtt_event_t;

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)

typedef struct {
  struct broker_t {
    struct address_t {
      const char* uri;
      const char* hostname;
      esp_mqtt_transport_t transport;
      const char* path;
      std::uint32_t port;
    } address;
    struct verification_t {
      bool use_global_ca_store;
      esp_err_t (*crt_bundle_attach)(void* conf);
      const char* certificate;
      std::size_t certificate_len;
      bool skip_cert_common_name_check;
    } verification;
  } broker;
  struct credentials_t {
    const char* username;
    const char* client_id;
    bool set_null_client_id;
    struct authentication_t {
      const char* password;
    } authentication;
  } credentials;
  struct session_t {
    bool disable_clean_session;
    int keepalive;
    esp_mqtt_protocol_ver_t protocol_ver;
  } session;
  struct network_t {
    int reconnect_timeout_ms;
    int timeout_ms;
    bool disable_auto_reconnect;
  } network;
  struct buffer_t {
    int size;
    int out_size;
  } buffer;
} esp_mqtt_client_config_t;

#else

typedef struct {
  const char* uri;
  const char* host;
  std::uint32_t port;
  const char* client_id;
  const char* username;
  const char* password;
  int keepalive;
  int disable_clean_session;
  bool disable_auto_reconnect;
  const char* cert_pem;
  esp_err_t (*crt_bundle_attach)(void* conf);
  bool skip_cert_common_name_check;
  esp_mqtt_transport_t transport;
  const char* path;
  int buffer_size;
  int out_buffer_size;
  int network_timeout_ms;
  esp_mqtt_protocol_ver_t protocol_ver;
} esp_mqtt_client_config_t;

#endif

esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t* config);
esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t client,
                                         esp_mqtt_event_id_t event,
                                         esp_event_handler_t event_handler,
                                         void* event_handler_arg);
esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t client);
esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t client);
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t client);
int esp_mqtt_client_publish(esp_mqtt_client_handle_t client,
                            const char* topic,
                            const char* data,
                            int len,
                            int qos,
                            int retain);
int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client,
                              const char* topic,
                              int qos);
int esp_mqtt_client_unsubscribe(esp_mqtt_client_handle_t client, const char* topic);

#ifdef __cplusplus
}
#endif

#endif  // THINGSLINK_ESP32_STUB_MQTT_CLIENT_H
