/*
 * ThingsLink ESP SDK - SoftAP Dual-Mode Provisioning + Long-Press Reset + Cloud Wi-Fi Clear
 *
 * Demonstrates:
 *   - ThingsLinkWiFiManager non-blocking Captive Portal HTML + 6 JSON APIs:
 *       GET  /api/info
 *       GET  /api/provisioning
 *       GET  /api/wifilist
 *       POST /api/wifisave
 *       GET  /api/wifistatus
 *       POST /api/reset
 *   - Anti-accidental-AP policy: once Wi-Fi credentials are saved in NVS, router outages
 *     retry in the background via ThingsLinkWiFiRetry and NEVER reopen the open SoftAP.
 *   - Non-blocking long-press reset button (GPIO 0 held LOW >= 3000 ms calls resetSettings()).
 *   - Optional cloud-triggered Wi-Fi clear via ThingsLinkWiFiClear::handlePropertySet()
 *     chained inside the application's onPropertySet() callback.
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdio>

using namespace thingslink::esp;

// Replace placeholders with values from your ThingsLink Console before flashing.
// Never commit or print real production secrets.
static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_softap_demo_001";

static constexpr std::uint8_t kResetButtonPin = 0U;  // Typical ESP32 BOOT button (active LOW)
static constexpr unsigned long kLongPressResetMs = 3000UL;
static constexpr unsigned long kReportIntervalMs = 15000UL;

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static ThingsLinkWiFiManager wifiManager("ThingsLink");

static void onAfterCloudWifiClear(void*) {
  Serial.println("[ThingsLink] Cloud wifi_clear completed; SoftAP portal is ready for reprovisioning");
}

static ThingsLinkWiFiClear wifiClear(client, wifiManager, onAfterCloudWifiClear);

static bool gRelayOn = false;
static bool gResetPressed = false;
static bool gResetTriggered = false;
static unsigned long gResetPressStartMs = 0UL;
static unsigned long gLastReportMs = 0UL;

static void onApStarted(void*) {
  const auto apSsid = wifiManager.getConfigPortalSsid();
  Serial.printf("[ThingsLink] SoftAP started: ssid=%.*s (open browser to configure Wi-Fi)\n",
                static_cast<int>(apSsid.size()), apSsid.data());
}

static void onSaveConfig(void*) {
  const auto ssid = wifiManager.getSavedSsid();
  Serial.printf("[ThingsLink] Wi-Fi saved & connected: ssid=%.*s\n",
                static_cast<int>(ssid.size()), ssid.data());
}

static void onConfigReset(void*) {
  Serial.println("[ThingsLink] Saved Wi-Fi credentials erased");
}

static void onReady(void*) {
  const auto dev = client.getDeviceKey();
  Serial.printf("[ThingsLink] MQTT Ready! device=%.*s\n",
                static_cast<int>(dev.size()), dev.data());
  gLastReportMs = millis() - kReportIntervalMs;
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] MQTT Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

static void onPropertySet(const PropertySetEvent& event, void*) {
  // Let ThingsLinkWiFiClear inspect top-level {"wifi_clear": true} first.
  if (wifiClear.handlePropertySet(event)) {
    Serial.println("[ThingsLink] Accepted cloud wifi_clear request (delayed reset scheduled)");
    return;
  }

  // Normal application property handling continues unaffected.
  const bool setTrue = event.propertiesJson.find("\"relay\":true") != std::string_view::npos;
  const bool setFalse = event.propertiesJson.find("\"relay\":false") != std::string_view::npos;
  if (setTrue || setFalse) {
    gRelayOn = setTrue;
    (void)client.replyPropertySet(event.requestId, ReplyStatus::Success,
                                  gRelayOn ? "{\"relay\":true}" : "{\"relay\":false}");
    return;
  }

  (void)client.replyPropertySet(event.requestId, ReplyStatus::Failed, "{}",
                                "UNSUPPORTED_PROPERTY", "Unsupported property key");
}

static void pollResetButtonNonBlocking() {
  const bool pressed = (digitalRead(kResetButtonPin) == LOW);
  const unsigned long nowMs = millis();

  if (pressed) {
    if (!gResetPressed) {
      gResetPressed = true;
      gResetTriggered = false;
      gResetPressStartMs = nowMs;
    } else if (!gResetTriggered && (nowMs - gResetPressStartMs) >= kLongPressResetMs) {
      gResetTriggered = true;
      Serial.println("[ThingsLink] Long-press reset (>= 3s) detected; clearing Wi-Fi settings");
      (void)wifiManager.resetSettings();
    }
  } else {
    gResetPressed = false;
    gResetTriggered = false;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(kResetButtonPin, INPUT_PULLUP);
  Serial.println("\n[ThingsLink] Booting SoftAP dual-mode provisioning example");

  // Optional custom CA for self-hosted deployments:
  // client.setCACert(kPrivateCaPem);

  // Development-only LAN override (NEVER enable in production):
  // client.allowInsecureDevelopment(/*allowInsecureTls=*/true, /*allowPlaintextTcp=*/false);

  client.enableDebuggingMessages(true);
  client.onReady(onReady);
  client.onError(onError);
  client.onPropertySet(onPropertySet);

  // Link MQTT client so ThingsLinkWiFiManager exclusively manages Wi-Fi STA/AP.
  wifiManager.linkMQTTClient(&client);
  wifiManager.setConfigPortalBlocking(false);
  wifiManager.setMinimumSignalQuality(8);
  wifiManager.enableDebuggingMessages(true);
  wifiManager.onApStarted(onApStarted);
  wifiManager.onSaveConfig(onSaveConfig);
  wifiManager.onConfigReset(onConfigReset);

  (void)wifiManager.begin();
}

void loop() {
  // Always non-blocking: reset button works during SoftAP portal AND during router outage.
  pollResetButtonNonBlocking();
  wifiManager.process();
  client.loop();

  if (!client.isReady()) {
    return;
  }

  const unsigned long nowMs = millis();
  if (nowMs - gLastReportMs >= kReportIntervalMs) {
    gLastReportMs = nowMs;
    char payload[96]{};
    const int n = std::snprintf(payload, sizeof(payload),
                                "{\"relay\":%s,\"uptimeSec\":%lu}",
                                gRelayOn ? "true" : "false",
                                nowMs / 1000UL);
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(payload)) {
      (void)client.reportProperty(std::string_view(payload, static_cast<std::size_t>(n)));
    }
  }
}
