/*
 * ThingsLink ESP SDK - Thing-Model Event Report (up/event/{eventKey})
 *
 * Demonstrates:
 *   - Mandatory SemVer modelVersion (each segment <= 65535)
 *   - Strict params object (no null values at any nesting depth; empty "{}" is allowed)
 *   - Non-blocking rate-limited event publishing after UTC time sync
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
static constexpr const char* kDeviceKey = "esp32_event_demo_001";

// Event reports require an explicit SemVer modelVersion (major.minor.patch, each <= 65535).
static constexpr const char* kEventModelVersion = "1.0.0";
static constexpr unsigned long kEventIntervalMs = 20000UL;

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static unsigned long gLastEventMs = 0UL;
static unsigned long gEventSeq = 0UL;

static void onReady(void*) {
  Serial.println("[ThingsLink] Ready for event reporting");
  // Example of an event with an empty params object "{}" (valid per ThingsLink contract).
  const Error err = client.reportEvent("device_ready", "{}", kEventModelVersion);
  Serial.printf("[ThingsLink] reportEvent(device_ready) err=%u\n", static_cast<unsigned>(err));
  gLastEventMs = millis();
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting event report example");

  // Optional custom CA / dev override:
  // client.setCACert(kPrivateCaPem);
  // client.allowInsecureDevelopment(true, false);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onReady(onReady);
  client.onError(onError);
}

void loop() {
  client.loop();

  if (!client.isReady()) {
    return;
  }

  const unsigned long nowMs = millis();
  if (nowMs - gLastEventMs >= kEventIntervalMs) {
    gLastEventMs = nowMs;
    ++gEventSeq;

    // Event params MUST be a JSON object and MUST NOT contain null at any level.
    char params[160]{};
    const int n = std::snprintf(
        params, sizeof(params),
        "{\"temperature\":72.5,\"threshold\":65.0,\"sequence\":%lu,\"zone\":\"boiler_a\"}",
        gEventSeq);
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(params)) {
      const Error err = client.reportEvent(
          "overheat_alert",
          std::string_view(params, static_cast<std::size_t>(n)),
          kEventModelVersion);
      Serial.printf("[ThingsLink] reportEvent(overheat_alert) seq=%lu err=%u\n",
                    gEventSeq, static_cast<unsigned>(err));
    }
  }
}
