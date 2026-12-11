/*
 * ThingsLink ESP SDK - Basic Connect (Project Certificate Dynamic Provisioning)
 *
 * Demonstrates POST /device/v1/certificate dynamic provisioning:
 *   - Leave kDeviceKey empty ("") to auto-derive a stable chip identity "esp32_<EFUSE_MAC>"
 *   - Optionally specify EITHER kTypeKey OR kProductIdentifier (mutually exclusive)
 *   - Production HTTPS + MQTTS (:8883) TLS enabled by default (fail-closed)
 *   - Uses the authoritative protocol_device_key returned by the platform for MQTT routing
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdio>

using namespace thingslink::esp;

// Replace placeholders before flashing. Never print secrets to Serial.
static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kApiBaseUrl = "https://api.example.thingslink.io";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";

// Leave empty to auto-derive "esp32_<12-HEX-EFUSE-MAC>".
static constexpr const char* kDeviceKey = "";

// Optional: set at most ONE of kTypeKey or kProductIdentifier (leave the other empty).
static constexpr const char* kTypeKey = "";
static constexpr const char* kProductIdentifier = "";

static constexpr unsigned long kReportIntervalMs = 15000UL;

static ThingsLinkMQTT client = ThingsLinkMQTT::withProjectCertificate(
    kMqttHost, kApiBaseUrl, kProjectKey, kDeviceKey, kTypeKey, kProductIdentifier);
static unsigned long gLastReportMs = 0UL;

static void onConnect(void*) {
  Serial.println("[ThingsLink] MQTT connected after certificate provisioning");
}

static void onReady(void*) {
  const auto proj = client.getProjectCode();
  const auto dev = client.getDeviceKey();
  const auto cid = client.getClientId();
  Serial.printf("[ThingsLink] Ready! projectCode=%.*s deviceKey=%.*s clientId=%.*s\n",
                static_cast<int>(proj.size()), proj.data(),
                static_cast<int>(dev.size()), dev.data(),
                static_cast<int>(cid.size()), cid.data());
  gLastReportMs = millis() - kReportIntervalMs;
}

static void onDisconnect(void*) {
  Serial.println("[ThingsLink] MQTT disconnected");
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u state=%u detail=%s\n",
                static_cast<unsigned>(err),
                static_cast<unsigned>(client.state()),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting project certificate provisioning example");

  // Optional custom CA for self-hosted HTTPS API + MQTTS broker:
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

    char payload[96]{};
    const int n = std::snprintf(payload, sizeof(payload), "{\"uptimeSec\":%lu}", nowMs / 1000UL);
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(payload)) {
      const Error err = client.reportProperty(std::string_view(payload, static_cast<std::size_t>(n)));
      Serial.printf("[ThingsLink] reportProperty err=%u\n", static_cast<unsigned>(err));
    }
  }
}
