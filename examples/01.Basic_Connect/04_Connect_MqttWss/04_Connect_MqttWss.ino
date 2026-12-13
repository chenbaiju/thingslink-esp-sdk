/*
 * ThingsLink ESP SDK - Basic Connect over Optional MQTT over WSS (443 /mqtt)
 *
 * Demonstrates connecting an ESP32 board to ThingsLink over fail-closed MQTT over WSS:
 *   - Uses configureMqttWssEndpoint("wss://<host>[:443]/mqtt") on top of standard v2 credentials
 *     (also composable with Legacy, Project Certificate, and Product Secret modes)
 *   - Enforces TLS 1.2+ certificate and hostname verification (never downgrades to ws://)
 *   - Gracefully handles Error::Unsupported on ESP8266 / ESP8285
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdio>

using namespace thingslink::esp;

// Replace placeholders with values from your ThingsLink Console before flashing.
// Never commit real production secrets to source control.
static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kMqttWssUri = "wss://mqtt.example.thingslink.io/mqtt";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_wss_demo_001";

static constexpr unsigned long kReportIntervalMs = 10000UL;

// Optional: for private/self-hosted deployments, pass your PEM root CA via client.setCACert().
// static const char kPrivateCaPem[] = R"PEM(
// -----BEGIN CERTIFICATE-----
// ...
// -----END CERTIFICATE-----
// )PEM";

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static bool gWssConfigured = false;
static unsigned long gLastReportMs = 0UL;
static unsigned long gReportCount = 0UL;

static void onConnect(void*) {
  Serial.println("[ThingsLink] MQTT over WSS connected (subscribing core topics & syncing UTC)");
}

static void onReady(void*) {
  const auto proj = client.getProjectCode();
  const auto dev = client.getDeviceKey();
  const auto wsPath = client.websocketPath();
  Serial.printf("[ThingsLink] WSS Ready! project=%.*s device=%.*s path=%.*s\n",
                static_cast<int>(proj.size()), proj.empty() ? "" : proj.data(),
                static_cast<int>(dev.size()), dev.empty() ? "" : dev.data(),
                static_cast<int>(wsPath.size()), wsPath.empty() ? "" : wsPath.data());
  gLastReportMs = millis() - kReportIntervalMs;
}

static void onDisconnect(void*) {
  Serial.println("[ThingsLink] MQTT over WSS disconnected (SDK will retry with backoff)");
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting optional MQTT over WSS example");

  // Optional custom CA certificate for private deployments:
  // client.setCACert(kPrivateCaPem);

  const Error wssErr = client.configureMqttWssEndpoint(kMqttWssUri);
  if (wssErr == Error::Unsupported) {
    Serial.println(
        "[ThingsLink] MQTT over WSS is unsupported on ESP8266/ESP8285 (never downgraded to ws://)");
    return;
  }
  if (wssErr != Error::Ok) {
    Serial.printf("[ThingsLink] Invalid WSS URI err=%u\n", static_cast<unsigned>(wssErr));
    return;
  }

  gWssConfigured = true;
  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onConnect(onConnect);
  client.onReady(onReady);
  client.onDisconnect(onDisconnect);
  client.onError(onError);
}

void loop() {
  if (!gWssConfigured) {
    delay(1000);
    return;
  }

  client.loop();

  if (!client.isReady()) {
    return;
  }

  const unsigned long nowMs = millis();
  if (nowMs - gLastReportMs >= kReportIntervalMs) {
    gLastReportMs = nowMs;
    ++gReportCount;

    char payload[128]{};
    const int n = std::snprintf(
        payload, sizeof(payload),
        "{\"temperature\":24.8,\"transport\":\"wss\",\"uptimeSec\":%lu,\"seq\":%lu}",
        nowMs / 1000UL, gReportCount);
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(payload)) {
      const Error err =
          client.reportProperty(std::string_view(payload, static_cast<std::size_t>(n)));
      Serial.printf("[ThingsLink] WSS reportProperty seq=%lu err=%u\n",
                    gReportCount, static_cast<unsigned>(err));
    }
  }
}
