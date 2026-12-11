/*
 * ThingsLink ESP SDK - Basic Connect (Product Secret One-Time Registration)
 *
 * Demonstrates POST /api/v1/emqx/register (or /register-by-product-identifier):
 *   - Cold boot registers once, atomically persists the one-time accessToken to ESP32 NVS,
 *     and performs mandatory byte-for-byte read-back verification before connecting MQTT
 *   - Warm boot restores persisted credentials from NVS with ZERO HTTP calls
 *   - Send 'r' over Serial to call client.clearStoredCredentials() and erase NVS credentials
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
static constexpr const char* kProjectCode = "your_project";

// Set kUseProductIdentifier = false to register by productKey, or true for productIdentifier.
static constexpr bool kUseProductIdentifier = false;
static constexpr const char* kProductKeyOrIdentifier = "YOUR_PRODUCT_KEY";
static constexpr const char* kProductSecret = "YOUR_PRODUCT_SECRET_AT_LEAST_32_CHARACTERS";

// Leave empty to auto-derive "esp32_<12-HEX-EFUSE-MAC>".
static constexpr const char* kDeviceKey = "";

static constexpr unsigned long kReportIntervalMs = 15000UL;

static ThingsLinkMQTT client = ThingsLinkMQTT::withProductSecret(
    kMqttHost, kApiBaseUrl, kProjectCode, kProductKeyOrIdentifier, kProductSecret,
    kUseProductIdentifier, kDeviceKey);
static unsigned long gLastReportMs = 0UL;

static void onConnect(void*) {
  Serial.println("[ThingsLink] MQTT connected (legacy credentials persisted in NVS)");
}

static void onReady(void*) {
  const auto proj = client.getProjectCode();
  const auto dev = client.getDeviceKey();
  Serial.printf("[ThingsLink] Ready! project=%.*s device=%.*s (send 'r' over Serial to clear NVS)\n",
                static_cast<int>(proj.size()), proj.data(),
                static_cast<int>(dev.size()), dev.data());
  gLastReportMs = millis() - kReportIntervalMs;
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u state=%u detail=%s\n",
                static_cast<unsigned>(err),
                static_cast<unsigned>(client.state()),
                (detail != nullptr) ? detail : "");
}

static void handleSerialCommand() {
  while (Serial.available() > 0) {
    const int ch = Serial.read();
    if (ch == 'r' || ch == 'R') {
      const Error err = client.clearStoredCredentials();
      Serial.printf("[ThingsLink] clearStoredCredentials err=%u (reboot device to re-provision)\n",
                    static_cast<unsigned>(err));
    }
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting product secret registration example");
  Serial.println("[ThingsLink] Send 'r' over Serial to clear persisted NVS credentials");

  // Optional custom CA for self-hosted deployments:
  // client.setCACert(kPrivateCaPem);

  // Development-only LAN override (NEVER enable in production):
  // client.allowInsecureDevelopment(/*allowInsecureTls=*/true, /*allowPlaintextTcp=*/false);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onConnect(onConnect);
  client.onReady(onReady);
  client.onError(onError);
}

void loop() {
  client.loop();
  handleSerialCommand();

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
