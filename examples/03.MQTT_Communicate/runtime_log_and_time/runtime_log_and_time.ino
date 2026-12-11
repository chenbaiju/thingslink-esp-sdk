/*
 * ThingsLink ESP SDK - Runtime Log, Authenticated Time Sync, Delayed Tasks & Device Info
 *
 * Demonstrates:
 *   - Sending reportRuntimeLog() right inside onConnect() BEFORE UTC time sync finishes
 *     (per ADR0366, runtime logs require only an active MQTT session and auto-track bootId/sequence)
 *   - Observing authenticated UTC time in onTimeSynced() / onReady() via getUtcMillis()
 *   - Scheduling non-blocking follow-up work via executeDelayed()
 *   - Explicitly calling reportDeviceInfo() on demand (SDK never reports properties automatically)
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdint>
#include <cstdio>

using namespace thingslink::esp;

static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_log_time_001";
static constexpr const char* kFirmwareVersion = "1.0.0";

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static bool gDeviceInfoReported = false;
static bool gHealthCheckScheduled = false;

static void printCurrentUtc(const char* tag) {
  std::uint64_t utcMs = 0;
  if (!client.getUtcMillis(utcMs)) {
    Serial.printf("[ThingsLink] %s: UTC clock not synced yet\n", tag);
    return;
  }
  char isoBuf[32]{};
  if (formatRfc3339Utc(utcMs, true, isoBuf) == Error::Ok) {
    Serial.printf("[ThingsLink] %s: utcMs=%llu rfc3339=%s\n",
                  tag, static_cast<unsigned long long>(utcMs), isoBuf);
  }
}

static void onDelayedHealthCheck(void*) {
  printCurrentUtc("delayed_task");
  const Error logErr = client.reportRuntimeLog(
      LogLevel::Info, "health", "periodic non-blocking delayed health check ok");
  Serial.printf("[ThingsLink] delayed reportRuntimeLog err=%u\n",
                static_cast<unsigned>(logErr));
  // Reschedule again in 30 seconds without blocking loop().
  (void)client.executeDelayed(30000ULL, onDelayedHealthCheck);
}

static void onConnect(void*) {
  Serial.println("[ThingsLink] MQTT connected (sending early boot runtime log before UTC sync)");
  const Error logErr = client.reportRuntimeLog(
      LogLevel::Info, "boot", "mqtt connected, awaiting authenticated utc time sync");
  Serial.printf("[ThingsLink] early reportRuntimeLog err=%u\n",
                static_cast<unsigned>(logErr));
}

static void onTimeSynced(void*) {
  printCurrentUtc("onTimeSynced");
}

static void onReady(void*) {
  printCurrentUtc("onReady");

  // Explicitly report firmware/SDK info only when your device's thing model supports these keys.
  if (!gDeviceInfoReported) {
    const Error infoErr = client.reportDeviceInfo(kFirmwareVersion);
    Serial.printf("[ThingsLink] explicit reportDeviceInfo err=%u\n",
                  static_cast<unsigned>(infoErr));
    if (infoErr == Error::Ok) {
      gDeviceInfoReported = true;
    }
  }

  // Schedule a non-blocking delayed task 5 seconds from now (once per boot).
  if (!gHealthCheckScheduled) {
    const Error delayErr = client.executeDelayed(5000ULL, onDelayedHealthCheck);
    Serial.printf("[ThingsLink] executeDelayed(5000ms) err=%u\n",
                  static_cast<unsigned>(delayErr));
    if (delayErr == Error::Ok) {
      gHealthCheckScheduled = true;
    }
  }
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting runtime log & authenticated time example");

  // Optional custom CA / dev override:
  // client.setCACert(kPrivateCaPem);
  // client.allowInsecureDevelopment(true, false);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onConnect(onConnect);
  client.onTimeSynced(onTimeSynced);
  client.onReady(onReady);
  client.onError(onError);
}

void loop() {
  client.loop();
}
