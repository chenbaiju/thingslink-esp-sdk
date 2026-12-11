/*
 * ThingsLink ESP SDK - Basic Connect (v2 Direct Credentials)
 *
 * Demonstrates one-device-one-secret v2 authentication:
 *   - Username: 64-char lowercase hex Access Token
 *   - Password: Project Key (tlp1.<projectCode>.<43-char-Base64URL>)
 *   - Production TLS on port 8883 enabled by default (fail-closed)
 *   - Non-blocking loop() with periodic QoS 1 property reporting after UTC sync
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
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_demo_001";

static constexpr unsigned long kReportIntervalMs = 10000UL;

// Optional: for private/self-hosted deployments, pass your PEM root CA via client.setCACert().
// static const char kPrivateCaPem[] = R"PEM(
// -----BEGIN CERTIFICATE-----
// ...
// -----END CERTIFICATE-----
// )PEM";

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static unsigned long gLastReportMs = 0UL;
static unsigned long gReportCount = 0UL;

static void onConnect(void*) {
  Serial.println("[ThingsLink] MQTT connected (subscribing core topics & syncing UTC)");
}

static void onReady(void*) {
  const auto proj = client.getProjectCode();
  const auto dev = client.getDeviceKey();
  const auto cid = client.getClientId();
  Serial.printf("[ThingsLink] Ready! project=%.*s device=%.*s clientId=%.*s\n",
                static_cast<int>(proj.size()), proj.data(),
                static_cast<int>(dev.size()), dev.data(),
                static_cast<int>(cid.size()), cid.data());
  gLastReportMs = millis() - kReportIntervalMs;
}

static void onDisconnect(void*) {
  Serial.println("[ThingsLink] MQTT disconnected (SDK will retry with backoff)");
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting v2 direct credentials example");

  // Optional custom CA certificate for private deployments:
  // client.setCACert(kPrivateCaPem);

  // Development-only LAN override (NEVER enable in production):
  // client.allowInsecureDevelopment(/*allowInsecureTls=*/true, /*allowPlaintextTcp=*/false);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onConnect(onConnect);
  client.onReady(onReady);
  client.onDisconnect(onDisconnect);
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
    ++gReportCount;

    char payload[128]{};
    const int n = std::snprintf(
        payload, sizeof(payload),
        "{\"temperature\":24.5,\"humidity\":52,\"uptimeSec\":%lu,\"seq\":%lu}",
        nowMs / 1000UL, gReportCount);
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(payload)) {
      const Error err = client.reportProperty(std::string_view(payload, static_cast<std::size_t>(n)));
      Serial.printf("[ThingsLink] reportProperty seq=%lu err=%u\n",
                    gReportCount, static_cast<unsigned>(err));
    }
  }
}
