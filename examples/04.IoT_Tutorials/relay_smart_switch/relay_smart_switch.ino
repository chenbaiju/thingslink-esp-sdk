/*
 * ThingsLink ESP SDK - IoT Tutorial: Smart Relay Switch (ESP32 & ESP8266)
 *
 * Production safety best practices demonstrated:
 *   - Safe OFF state applied immediately in setup() before Wi-Fi/MQTT startup
 *   - Absolute state control ONLY (no "toggle" cloud command, preventing QoS 1 redelivery flips)
 *   - Strict top-level JSON parsing via SDK validateJson() for both onPropertySet & onCommand
 *   - Non-blocking 50 ms physical button debounce + immediate cloud state sync
 *   - Built-in SDK idempotent deduplication ring protects against duplicate QoS 1 commands
 *
 * ESP8266 TLS Note:
 *   ESP8266 has no built-in root CA bundle. Before production deployment on ESP8266:
 *     1. Sync wall clock via configTime(0, 0, "pool.ntp.org", "time.nist.gov");
 *     2. Provide your PEM root CA via client.setCACert(kRootCaPem);
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdint>
#include <cstdio>

using namespace thingslink::esp;

// Set to 1 for active-LOW optocoupler relay boards, or 0 for active-HIGH boards.
#ifndef RELAY_ACTIVE_LOW
#define RELAY_ACTIVE_LOW 0
#endif

#if defined(ARDUINO_ARCH_ESP8266)
static constexpr std::uint8_t kRelayPin = 12U;   // GPIO12 (NodeMCU D6, safe boot pin)
static constexpr std::uint8_t kButtonPin = 0U;   // GPIO0 (FLASH button, active LOW)
#else
static constexpr std::uint8_t kRelayPin = 2U;    // GPIO2 (adjust for your ESP32 board)
static constexpr std::uint8_t kButtonPin = 0U;   // GPIO0 (BOOT button, active LOW)
#endif

// Replace placeholders with values from your ThingsLink Console before flashing.
static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp_relay_001";

static constexpr unsigned long kDebounceMs = 50UL;
static constexpr unsigned long kHeartbeatIntervalMs = 30000UL;

// Optional PEM root CA (mandatory on ESP8266 when TLS is enabled):
// static const char kRootCaPem[] = R"PEM(
// -----BEGIN CERTIFICATE-----
// ...
// -----END CERTIFICATE-----
// )PEM";

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);

static bool gRelayOn = false;
static unsigned long gLastHeartbeatMs = 0UL;

// Non-blocking physical button debounce state
static bool gLastRawPressed = false;
static bool gStablePressed = false;
static unsigned long gDebounceStartMs = 0UL;

// --- Minimal zero-dependency top-level JSON boolean extractor (post-validateJson) ---

static bool isJsonWs(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static void skipJsonWs(std::string_view sv, std::size_t& pos) noexcept {
  while (pos < sv.size() && isJsonWs(sv[pos])) {
    ++pos;
  }
}

static bool skipJsonString(std::string_view sv, std::size_t& pos) noexcept {
  if (pos >= sv.size() || sv[pos] != '"') {
    return false;
  }
  ++pos;
  while (pos < sv.size()) {
    const char c = sv[pos++];
    if (c == '\\') {
      if (pos >= sv.size()) {
        return false;
      }
      ++pos;
    } else if (c == '"') {
      return true;
    }
  }
  return false;
}

static bool skipJsonValue(std::string_view sv, std::size_t& pos) noexcept {
  skipJsonWs(sv, pos);
  if (pos >= sv.size()) {
    return false;
  }
  const char c = sv[pos];
  if (c == '"') {
    return skipJsonString(sv, pos);
  }
  if (c == '{' || c == '[') {
    std::size_t depth = 0U;
    while (pos < sv.size()) {
      const char ch = sv[pos];
      if (ch == '"') {
        if (!skipJsonString(sv, pos)) {
          return false;
        }
        continue;
      }
      if (ch == '{' || ch == '[') {
        ++depth;
      } else if (ch == '}' || ch == ']') {
        if (depth == 0U) {
          return false;
        }
        --depth;
        if (depth == 0U) {
          ++pos;
          return true;
        }
      }
      ++pos;
    }
    return false;
  }
  while (pos < sv.size() && sv[pos] != ',' && sv[pos] != '}' && sv[pos] != ']' &&
         !isJsonWs(sv[pos])) {
    ++pos;
  }
  return true;
}

static bool extractTopLevelBool(std::string_view json,
                                std::string_view expectedKey,
                                bool& outValue) noexcept {
  if (validateJson(json) != Error::Ok) {
    return false;
  }
  std::size_t pos = 0U;
  skipJsonWs(json, pos);
  if (pos >= json.size() || json[pos] != '{') {
    return false;
  }
  ++pos;
  skipJsonWs(json, pos);
  if (pos < json.size() && json[pos] == '}') {
    return false;
  }
  while (pos < json.size()) {
    skipJsonWs(json, pos);
    const std::size_t keyStart = pos;
    if (!skipJsonString(json, pos)) {
      return false;
    }
    const std::string_view rawKey = json.substr(keyStart + 1U, (pos - keyStart) - 2U);
    skipJsonWs(json, pos);
    if (pos >= json.size() || json[pos] != ':') {
      return false;
    }
    ++pos;
    skipJsonWs(json, pos);
    const std::size_t valStart = pos;
    if (!skipJsonValue(json, pos)) {
      return false;
    }
    const std::string_view valSlice = json.substr(valStart, pos - valStart);
    if (rawKey == expectedKey) {
      if (valSlice == "true") {
        outValue = true;
        return true;
      }
      if (valSlice == "false") {
        outValue = false;
        return true;
      }
      return false;
    }
    skipJsonWs(json, pos);
    if (pos < json.size() && json[pos] == ',') {
      ++pos;
      continue;
    }
    break;
  }
  return false;
}

// --- Hardware & Cloud Synchronization ---

static void applyRelayState(bool on) noexcept {
  gRelayOn = on;
#if RELAY_ACTIVE_LOW
  digitalWrite(kRelayPin, on ? LOW : HIGH);
#else
  digitalWrite(kRelayPin, on ? HIGH : LOW);
#endif
}

static void reportRelayState() {
  if (!client.isReady()) {
    return;
  }
  char payload[96]{};
  const int n = std::snprintf(payload, sizeof(payload),
                              "{\"relay\":%s,\"uptimeSec\":%lu}",
                              gRelayOn ? "true" : "false",
                              millis() / 1000UL);
  if (n > 0 && static_cast<std::size_t>(n) < sizeof(payload)) {
    const Error err = client.reportProperty(std::string_view(payload, static_cast<std::size_t>(n)));
    Serial.printf("[Relay] reportProperty relay=%s err=%u\n",
                  gRelayOn ? "ON" : "OFF", static_cast<unsigned>(err));
  }
}

static void onPropertySet(const PropertySetEvent& event, void*) {
  bool targetOn = false;
  if (!extractTopLevelBool(event.propertiesJson, "relay", targetOn)) {
    (void)client.replyPropertySet(
        event.requestId, ReplyStatus::Failed, "{}",
        "INVALID_RELAY_STATE", "Expected top-level boolean 'relay'");
    return;
  }

  applyRelayState(targetOn);
  const char* replyJson = gRelayOn ? "{\"relay\":true}" : "{\"relay\":false}";
  const Error err = client.replyPropertySet(event.requestId, ReplyStatus::Success, replyJson);
  Serial.printf("[Relay] property/set -> %s replyErr=%u\n",
                gRelayOn ? "ON" : "OFF", static_cast<unsigned>(err));
  reportRelayState();
}

static void onCommand(const CommandEvent& event, void*) {
  // Absolute state command ONLY ("set_relay" with {"state":true/false}).
  // SDK's built-in idempotent dedup ring suppresses duplicate QoS 1 redeliveries automatically.
  if (event.commandKey != "set_relay") {
    (void)client.replyCommand(
        event.commandId, ReplyStatus::Failed, "{}",
        "UNSUPPORTED_COMMAND", "Only absolute 'set_relay' command is supported");
    return;
  }

  bool targetOn = false;
  if (!extractTopLevelBool(event.inputJson, "state", targetOn)) {
    (void)client.replyCommand(
        event.commandId, ReplyStatus::Failed, "{}",
        "INVALID_INPUT", "Expected top-level boolean 'state'");
    return;
  }

  applyRelayState(targetOn);
  const char* outJson = gRelayOn ? "{\"state\":true}" : "{\"state\":false}";
  const Error err = client.replyCommand(event.commandId, ReplyStatus::Success, outJson);
  Serial.printf("[Relay] command(set_relay) -> %s replyErr=%u\n",
                gRelayOn ? "ON" : "OFF", static_cast<unsigned>(err));
  reportRelayState();
}

static void onReady(void*) {
  Serial.println("[Relay] Connected & UTC synced; reporting initial safe relay state");
  gLastHeartbeatMs = millis();
  reportRelayState();
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[Relay] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

static void pollPhysicalButtonNonBlocking() {
  const bool rawPressed = (digitalRead(kButtonPin) == LOW);
  const unsigned long nowMs = millis();

  if (rawPressed != gLastRawPressed) {
    gLastRawPressed = rawPressed;
    gDebounceStartMs = nowMs;
  }
  if ((nowMs - gDebounceStartMs) >= kDebounceMs && rawPressed != gStablePressed) {
    gStablePressed = rawPressed;
    if (gStablePressed) {
      applyRelayState(!gRelayOn);
      Serial.printf("[Relay] Local button press -> %s\n", gRelayOn ? "ON" : "OFF");
      reportRelayState();
    }
  }
}

void setup() {
  // Apply safe OFF state BEFORE any Wi-Fi/MQTT activity.
  pinMode(kRelayPin, OUTPUT);
  applyRelayState(false);
  pinMode(kButtonPin, INPUT_PULLUP);

  Serial.begin(115200);
  Serial.println("\n[Relay] Smart switch booted in safe OFF state");

  // Production TLS: call client.setCACert(kRootCaPem) for private CA or ESP8266 BearSSL.
  // client.setCACert(kRootCaPem);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onReady(onReady);
  client.onPropertySet(onPropertySet);
  client.onCommand(onCommand);
  client.onError(onError);
}

void loop() {
  pollPhysicalButtonNonBlocking();
  client.loop();

  if (!client.isReady()) {
    return;
  }
  const unsigned long nowMs = millis();
  if ((nowMs - gLastHeartbeatMs) >= kHeartbeatIntervalMs) {
    gLastHeartbeatMs = nowMs;
    reportRelayState();
  }
}
