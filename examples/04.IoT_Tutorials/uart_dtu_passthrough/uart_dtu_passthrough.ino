/*
 * ThingsLink ESP SDK - IoT Tutorial: UART / RS485 / Modbus DTU Passthrough (ESP32 & ESP8266)
 *
 * Demonstrates:
 *   - Exact DATA stream downlink subscription via subscribeData("uart/rx", ...)
 *     (NEVER subscribes to broad "down/#", remaining compliant with ThingsLink DATA ACLs)
 *   - Non-blocking UART frame accumulation (256-byte fixed buffer + 50 ms inter-frame idle timeout)
 *   - Transparent binary uplink on publishData("uart/tx", ..., qos=1) with offline drop accounting
 *   - Periodic sanitized link statistics via reportRuntimeLog() (never logs raw UART payload bytes)
 *
 * Topic Route Note:
 *   - Default ThingsLink DATA streams use up/data/<identifier> and down/data/<identifier>/set
 *     (so subscribing to a default stream passes "<identifier>/set" to subscribeData()).
 *   - Multi-segment suffixes shown here (e.g. "uart/rx", "uart/tx") correspond to advanced custom
 *     literal MQTT topic pairs configured in the console.
 *
 * Hardware Port Tip:
 *   This example uses Serial for zero-dependency portability across ESP32 and ESP8266.
 *   On ESP32 boards with dedicated RS485/Modbus UARTs, swap Serial for Serial2 (e.g., GPIO 16/17)
 *   to keep Serial strictly for debug logs.
 *
 * ESP8266 TLS Note:
 *   Call configTime(...) for NTP and client.setCACert(kRootCaPem) in production on ESP8266.
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>

using namespace thingslink::esp;

static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp_dtu_001";

static constexpr const char* kUplinkStream = "uart/tx";
static constexpr const char* kDownlinkStream = "uart/rx";

static constexpr std::size_t kMaxUartFrameBytes = 256U;
static constexpr unsigned long kFrameIdleTimeoutMs = 50UL;
static constexpr unsigned long kStatsLogIntervalMs = 60000UL;

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);

static std::uint8_t gUartFrameBuf[kMaxUartFrameBytes]{};
static std::size_t gUartFrameLen = 0U;
static unsigned long gLastUartByteMs = 0UL;
static unsigned long gLastStatsLogMs = 0UL;

static std::uint32_t gRxFrames = 0U;
static std::uint32_t gTxFrames = 0U;
static std::uint32_t gDroppedFrames = 0U;

static void onUartDownlink(const DataMessageEvent& event, void*) {
  if (event.payload != nullptr && event.length > 0U) {
    // Transparent raw binary forwarding to UART / RS485 bus (never log sensitive payload bytes).
    (void)Serial.write(event.payload, event.length);
  }
  ++gRxFrames;
}

static void flushUartFrameToCloud() {
  if (gUartFrameLen == 0U) {
    return;
  }
  if (client.isReady()) {
    const Error err = client.publishData(kUplinkStream, gUartFrameBuf, gUartFrameLen, /*qos=*/1U);
    if (err == Error::Ok) {
      ++gTxFrames;
    } else {
      ++gDroppedFrames;
    }
  } else {
    // Drop gracefully when offline to avoid blocking loop() or growing heap buffers.
    ++gDroppedFrames;
  }
  gUartFrameLen = 0U;
}

static void pollUartNonBlocking() {
  const unsigned long nowMs = millis();

  while (Serial.available() > 0) {
    const int ch = Serial.read();
    if (ch < 0) {
      break;
    }
    gUartFrameBuf[gUartFrameLen++] = static_cast<std::uint8_t>(ch & 0xFF);
    gLastUartByteMs = nowMs;
    if (gUartFrameLen >= kMaxUartFrameBytes) {
      flushUartFrameToCloud();
    }
  }

  if (gUartFrameLen > 0U && (nowMs - gLastUartByteMs) >= kFrameIdleTimeoutMs) {
    flushUartFrameToCloud();
  }
}

static void reportSanitizedLinkStats() {
  if (!client.isMqttConnected()) {
    return;
  }
  char msg[96]{};
  const int n = std::snprintf(
      msg, sizeof(msg),
      "rxFrames=%lu txFrames=%lu droppedFrames=%lu",
      static_cast<unsigned long>(gRxFrames),
      static_cast<unsigned long>(gTxFrames),
      static_cast<unsigned long>(gDroppedFrames));
  if (n > 0 && static_cast<std::size_t>(n) < sizeof(msg)) {
    (void)client.reportRuntimeLog(
        LogLevel::Info, "dtu", std::string_view(msg, static_cast<std::size_t>(n)));
  }
}

static void onReady(void*) {
  gLastStatsLogMs = millis();
  reportSanitizedLinkStats();
}

static void onError(Error err, const char* detail, void*) {
  // Keep error output minimal on shared Serial; route to debug UART when using Serial2 on ESP32.
  (void)err;
  (void)detail;
}

void setup() {
  Serial.begin(115200);

  // Production TLS: call client.setCACert(kRootCaPem) on private deployments or ESP8266.
  // client.setCACert(kRootCaPem);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.onReady(onReady);
  client.onError(onError);

  // Subscribe exact DATA downlink stream (auto re-subscribed after reconnect).
  (void)client.subscribeData(kDownlinkStream, onUartDownlink);
}

void loop() {
  pollUartNonBlocking();
  client.loop();

  const unsigned long nowMs = millis();
  if (client.isMqttConnected() && (nowMs - gLastStatsLogMs) >= kStatsLogIntervalMs) {
    gLastStatsLogMs = nowMs;
    reportSanitizedLinkStats();
  }
}
