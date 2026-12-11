/*
 * ThingsLink ESP SDK - Property Report and Cloud Property Set
 *
 * Demonstrates:
 *   - Periodic QoS 1 property reporting with optional SemVer modelVersion
 *   - Receiving down/property/set and replying via replyPropertySet()
 *     with ReplyStatus::Ack, ReplyStatus::Success, and ReplyStatus::Failed
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdio>

using namespace thingslink::esp;

static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_prop_demo_001";

// Optional SemVer modelVersion; leave "" to let platform infer default bound model.
static constexpr const char* kModelVersion = "1.0.0";
static constexpr unsigned long kReportIntervalMs = 10000UL;

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static bool gRelayOn = false;
static unsigned long gLastReportMs = 0UL;

static void reportCurrentState() {
  char payload[128]{};
  const int n = std::snprintf(
      payload, sizeof(payload),
      "{\"relay\":%s,\"uptimeSec\":%lu}",
      gRelayOn ? "true" : "false",
      millis() / 1000UL);
  if (n > 0 && static_cast<std::size_t>(n) < sizeof(payload)) {
    const Error err = client.reportProperty(
        std::string_view(payload, static_cast<std::size_t>(n)), kModelVersion);
    Serial.printf("[ThingsLink] reportProperty err=%u\n", static_cast<unsigned>(err));
  }
}

static void onPropertySet(const PropertySetEvent& event, void*) {
  Serial.printf("[ThingsLink] property/set id=%.*s attempt=%lu body=%.*s\n",
                static_cast<int>(event.requestId.size()), event.requestId.data(),
                static_cast<unsigned long>(event.attempt),
                static_cast<int>(event.propertiesJson.size()), event.propertiesJson.data());

  // Optional intermediate ACK before applying hardware state.
  (void)client.replyPropertySet(event.requestId, ReplyStatus::Ack, "{}");

  // Simple zero-dependency check for boolean "relay" key.
  const bool setTrue = event.propertiesJson.find("\"relay\":true") != std::string_view::npos;
  const bool setFalse = event.propertiesJson.find("\"relay\":false") != std::string_view::npos;

  if (setTrue || setFalse) {
    gRelayOn = setTrue;
    char outJson[64]{};
    const int n = std::snprintf(outJson, sizeof(outJson), "{\"relay\":%s}",
                                gRelayOn ? "true" : "false");
    const std::string_view outView =
        (n > 0 && static_cast<std::size_t>(n) < sizeof(outJson))
            ? std::string_view(outJson, static_cast<std::size_t>(n))
            : std::string_view("{}");
    const Error err = client.replyPropertySet(event.requestId, ReplyStatus::Success, outView);
    Serial.printf("[ThingsLink] replyPropertySet(Success) err=%u\n", static_cast<unsigned>(err));
    reportCurrentState();
    return;
  }

  const Error err = client.replyPropertySet(
      event.requestId, ReplyStatus::Failed, "{}",
      "UNSUPPORTED_PROPERTY", "Expected boolean property 'relay'");
  Serial.printf("[ThingsLink] replyPropertySet(Failed) err=%u\n", static_cast<unsigned>(err));
}

static void onReady(void*) {
  Serial.println("[ThingsLink] Ready for property reporting and property/set");
  gLastReportMs = millis() - kReportIntervalMs;
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting property report & set example");

  // Optional custom CA / dev override:
  // client.setCACert(kPrivateCaPem);
  // client.allowInsecureDevelopment(true, false);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onReady(onReady);
  client.onPropertySet(onPropertySet);
  client.onError(onError);
}

void loop() {
  client.loop();

  if (!client.isReady()) {
    return;
  }

  const unsigned long nowMs = millis();
  if (nowMs - gLastReportMs >= kReportIntervalMs) {
    gLastReportMs = nowMs;
    reportCurrentState();
  }
}
