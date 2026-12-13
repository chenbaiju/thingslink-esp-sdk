#include "ThingsLinkTransport.h"

#include <esp_crt_bundle.h>
#include <esp_idf_version.h>
#include <freertos/semphr.h>
#include <mbedtls/x509.h>
#include <mqtt_client.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int gPassed = 0;
int gFailed = 0;

void checkImpl(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::fprintf(stderr, "FAIL test_esp32_transport_wss.cpp:%d: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

struct CapturedIdfConfig {
  int initCalls{0};
  int startCalls{0};
  int stopCalls{0};
  int destroyCalls{0};
  std::string host;
  std::uint32_t port{0};
  esp_mqtt_transport_t transport{MQTT_TRANSPORT_UNKNOWN};
  std::string path;
  bool pathWasNull{true};
  const char* certPem{nullptr};
  bool usedCrtBundle{false};
  bool skipCnCheck{false};
  esp_event_handler_t registeredHandler{nullptr};
  void* registeredArg{nullptr};
  esp_mqtt_client_handle_t handle{nullptr};

  void reset() {
    initCalls = 0;
    startCalls = 0;
    stopCalls = 0;
    destroyCalls = 0;
    host.clear();
    port = 0;
    transport = MQTT_TRANSPORT_UNKNOWN;
    path.clear();
    pathWasNull = true;
    certPem = nullptr;
    usedCrtBundle = false;
    skipCnCheck = false;
    registeredHandler = nullptr;
    registeredArg = nullptr;
    handle = nullptr;
  }
};

CapturedIdfConfig gStub{};
int gDummyMutex = 1;
int gDummyClient = 1;

}  // namespace

extern "C" {

SemaphoreHandle_t xSemaphoreCreateMutex(void) {
  return &gDummyMutex;
}

SemaphoreHandle_t xSemaphoreCreateBinary(void) {
  return &gDummyMutex;
}

void vSemaphoreDelete(SemaphoreHandle_t) {}

BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t) {
  return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t) {
  return pdTRUE;
}

esp_err_t esp_crt_bundle_attach(void*) {
  return ESP_OK;
}

esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t* config) {
  ++gStub.initCalls;
  if (config == nullptr) {
    return nullptr;
  }
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  gStub.host = (config->broker.address.hostname != nullptr) ? config->broker.address.hostname : "";
  gStub.port = config->broker.address.port;
  gStub.transport = config->broker.address.transport;
  gStub.pathWasNull = (config->broker.address.path == nullptr);
  gStub.path = (config->broker.address.path != nullptr) ? config->broker.address.path : "";
  gStub.certPem = config->broker.verification.certificate;
  gStub.usedCrtBundle = (config->broker.verification.crt_bundle_attach == &esp_crt_bundle_attach);
  gStub.skipCnCheck = config->broker.verification.skip_cert_common_name_check;
#else
  gStub.host = (config->host != nullptr) ? config->host : "";
  gStub.port = config->port;
  gStub.transport = config->transport;
  gStub.pathWasNull = (config->path == nullptr);
  gStub.path = (config->path != nullptr) ? config->path : "";
  gStub.certPem = config->cert_pem;
  gStub.usedCrtBundle = (config->crt_bundle_attach == &esp_crt_bundle_attach);
  gStub.skipCnCheck = config->skip_cert_common_name_check;
#endif
  gStub.handle = reinterpret_cast<esp_mqtt_client_handle_t>(&gDummyClient);
  return gStub.handle;
}

esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t,
                                         esp_mqtt_event_id_t,
                                         esp_event_handler_t event_handler,
                                         void* event_handler_arg) {
  gStub.registeredHandler = event_handler;
  gStub.registeredArg = event_handler_arg;
  return ESP_OK;
}

esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t) {
  ++gStub.startCalls;
  return ESP_OK;
}

esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t) {
  ++gStub.stopCalls;
  return ESP_OK;
}

esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t) {
  ++gStub.destroyCalls;
  return ESP_OK;
}

int esp_mqtt_client_publish(esp_mqtt_client_handle_t, const char*, const char*, int, int, int) {
  return 1;
}

int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t, const char*, int) {
  return 1;
}

int esp_mqtt_client_unsubscribe(esp_mqtt_client_handle_t, const char*) {
  return 1;
}

}  // extern "C"

namespace {

using namespace thingslink::esp;

constexpr char kTestCaPem[] =
    "-----BEGIN CERTIFICATE-----\nMIIBFAKE\n-----END CERTIFICATE-----\n";
constexpr char kAccessToken[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr char kProjectKey[] =
    "tlp1.proj_1.AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAE";

MqttConnectConfig makeBaseConfig() {
  MqttConnectConfig cfg{};
  cfg.host = "wss.example.thingslink.io";
  cfg.port = kDefaultMqttWssPort;
  cfg.clientId = "tl-esp-proj_1-dev_wss";
  cfg.username = kAccessToken;
  cfg.password = kProjectKey;
  cfg.useTls = true;
  cfg.allowInsecureSkipVerify = false;
  cfg.caCertPem = kTestCaPem;
  cfg.keepAliveSec = 60U;
  cfg.networkTimeoutMs = 10000U;
  cfg.cleanSession = true;
  cfg.transportMode = TransportMode::MqttWss;
  cfg.websocketPath = "/mqtt";
  return cfg;
}

struct CapturedEvent {
  TransportEventType type{TransportEventType::Disconnected};
  int nativeCode{0};
};

void collectEvent(const TransportEvent& ev, void* ctx) {
  auto* list = static_cast<std::vector<CapturedEvent>*>(ctx);
  list->push_back(CapturedEvent{ev.type, ev.nativeCode});
}

void testEsp32WssAndTlsBehavior() {
  Esp32MqttTransport transport;

  // 1. Default MqttTls passes MQTT_TRANSPORT_OVER_SSL and null path
  {
    gStub.reset();
    MqttConnectConfig cfg = makeBaseConfig();
    cfg.transportMode = TransportMode::MqttTls;
    cfg.port = kDefaultMqttTlsPort;
    cfg.websocketPath = nullptr;
    CHECK(transport.connect(cfg) == Error::Ok);
    CHECK(gStub.initCalls == 1 && gStub.startCalls == 1);
    CHECK(gStub.transport == MQTT_TRANSPORT_OVER_SSL);
    CHECK(gStub.port == 8883U);
    CHECK(gStub.pathWasNull);
    CHECK(gStub.certPem == kTestCaPem);
    CHECK(!gStub.skipCnCheck);
  }

  // 2. MqttWss with explicit path "/mqtt" and custom CA PEM
  {
    gStub.reset();
    MqttConnectConfig cfg = makeBaseConfig();
    CHECK(transport.connect(cfg) == Error::Ok);
    CHECK(gStub.initCalls == 1 && gStub.startCalls == 1);
    CHECK(gStub.host == "wss.example.thingslink.io");
    CHECK(gStub.transport == MQTT_TRANSPORT_OVER_WSS);
    CHECK(gStub.port == 443U);
    CHECK(!gStub.pathWasNull && gStub.path == "/mqtt");
    CHECK(gStub.certPem == kTestCaPem);
    CHECK(!gStub.usedCrtBundle);
    CHECK(!gStub.skipCnCheck);
  }

  // 3. MqttWss with nullptr websocketPath defaults to "/mqtt" and attaches crt_bundle when no CA
  {
    gStub.reset();
    MqttConnectConfig cfg = makeBaseConfig();
    cfg.port = 18444U;
    cfg.websocketPath = nullptr;
    cfg.caCertPem = nullptr;
    CHECK(transport.connect(cfg) == Error::Ok);
    CHECK(gStub.transport == MQTT_TRANSPORT_OVER_WSS);
    CHECK(gStub.port == 18444U);
    CHECK(!gStub.pathWasNull && gStub.path == "/mqtt");
    CHECK(gStub.certPem == nullptr);
    CHECK(gStub.usedCrtBundle);
    CHECK(!gStub.skipCnCheck);
  }

  // 4. MqttWss with custom path "/edge/mqtt"
  {
    gStub.reset();
    MqttConnectConfig cfg = makeBaseConfig();
    cfg.port = 8443U;
    cfg.websocketPath = "/edge/mqtt";
    CHECK(transport.connect(cfg) == Error::Ok);
    CHECK(gStub.transport == MQTT_TRANSPORT_OVER_WSS);
    CHECK(gStub.port == 8443U);
    CHECK(gStub.path == "/edge/mqtt");
  }

  // 5. MqttWss with useTls=false fails closed BEFORE esp_mqtt_client_init is invoked
  {
    gStub.reset();
    MqttConnectConfig cfg = makeBaseConfig();
    cfg.useTls = false;
    CHECK(transport.connect(cfg) == Error::TlsFailed);
    CHECK(gStub.initCalls == 0);
  }

  // 6. TLS cert verification failure over WSS classifies strictly as TransportEventType::TlsFailed
  {
    gStub.reset();
    MqttConnectConfig cfg = makeBaseConfig();
    CHECK(transport.connect(cfg) == Error::Ok);
    CHECK(gStub.registeredHandler != nullptr);

    esp_mqtt_error_codes_t errCodes{};
    errCodes.error_type = MQTT_ERROR_TYPE_TCP_TRANSPORT;
    errCodes.esp_tls_stack_err = MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
    errCodes.esp_tls_cert_verify_flags = 0x08;

    esp_mqtt_event_t ev{};
    ev.event_id = MQTT_EVENT_ERROR;
    ev.client = gStub.handle;
    ev.error_handle = &errCodes;
    gStub.registeredHandler(gStub.registeredArg, "MQTT_EVENTS", MQTT_EVENT_ERROR, &ev);

    std::vector<CapturedEvent> events;
    transport.poll(&collectEvent, &events);
    CHECK(events.size() == 1U);
    CHECK(events[0].type == TransportEventType::TlsFailed);
    CHECK(events[0].nativeCode == 0x08);
  }

  // 7. Auth refusal over WSS classifies as AuthRejected
  {
    gStub.reset();
    MqttConnectConfig cfg = makeBaseConfig();
    CHECK(transport.connect(cfg) == Error::Ok);

    esp_mqtt_error_codes_t errCodes{};
    errCodes.error_type = MQTT_ERROR_TYPE_CONNECTION_REFUSED;
    errCodes.connect_return_code = MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED;

    esp_mqtt_event_t ev{};
    ev.event_id = MQTT_EVENT_ERROR;
    ev.client = gStub.handle;
    ev.error_handle = &errCodes;
    gStub.registeredHandler(gStub.registeredArg, "MQTT_EVENTS", MQTT_EVENT_ERROR, &ev);

    std::vector<CapturedEvent> events;
    transport.poll(&collectEvent, &events);
    CHECK(events.size() == 1U);
    CHECK(events[0].type == TransportEventType::AuthRejected);
    CHECK(events[0].nativeCode == kMqttConnRefuseNotAuthorized);
  }

  transport.disconnect();
}

}  // namespace

int main() {
  testEsp32WssAndTlsBehavior();
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  std::printf("[SUITE] test_esp32_transport_wss_idf5: passed=%d failed=%d\n", gPassed, gFailed);
#else
  std::printf("[SUITE] test_esp32_transport_wss_idf4: passed=%d failed=%d\n", gPassed, gFailed);
#endif
  return gFailed == 0 ? 0 : 1;
}
