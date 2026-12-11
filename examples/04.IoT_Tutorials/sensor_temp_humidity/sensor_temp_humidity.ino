/*
 * ThingsLink ESP SDK - IoT Tutorial: Temperature & Humidity Sensor (ESP32 & ESP8266)
 *
 * Demonstrates:
 *   - Zero external sensor library dependency out of the box via readSensorSample()
 *     (includes commented hook showing how to swap in DHT22 / SHT30 / BME280)
 *   - Configurable non-blocking periodic reportProperty() (default 10 s)
 *   - Hysteresis high-temperature alarm state machine (trigger at threshold, clear at threshold - 2 C)
 *     publishing strict Thing-Model reportEvent("high_temperature", ..., "1.0.0")
 *   - Cloud dynamic reconfiguration via onPropertySet() for report_interval_s [5..3600]
 *     and temp_alarm_c [-40..125] with strict range validation
 *
 * ESP8266 TLS Note:
 *   Call configTime(...) for NTP and client.setCACert(kRootCaPem) in production on ESP8266.
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace thingslink::esp;

static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp_sensor_th_001";

static constexpr const char* kEventModelVersion = "1.0.0";
static constexpr float kAlarmHysteresisC = 2.0f;
static constexpr std::uint32_t kMinIntervalSec = 5U;
static constexpr std::uint32_t kMaxIntervalSec = 3600U;
static constexpr float kMinAlarmTempC = -40.0f;
static constexpr float kMaxAlarmTempC = 125.0f;

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);

static unsigned long gReportIntervalMs = 10000UL;
static unsigned long gLastReportMs = 0UL;
static float gAlarmHighC = 35.0f;
static bool gHighTempAlarmActive = false;
static std::uint32_t gSampleIndex = 0U;

// --- Sensor Abstraction (zero external library required by default) ---

static bool readSensorSample(float& outTempC, float& outHumidityPct) {
  // Replace with your real hardware driver (e.g., DHT22 / SHT30 / BME280):
  // #if 0
  //   float t = sht30.readTemperature();
  //   float h = sht30.readHumidity();
  //   if (std::isnan(t) || std::isnan(h)) return false;
  //   outTempC = t;
  //   outHumidityPct = h;
  //   return true;
  // #endif

  // Deterministic built-in wave (24.0 C .. 37.0 C) for immediate compile & testing.
  const std::uint32_t phase = gSampleIndex % 26U;
  const float delta = (phase <= 13U) ? static_cast<float>(phase) : static_cast<float>(26U - phase);
  outTempC = 24.0f + delta;
  outHumidityPct = 55.0f - (delta * 0.5f);
  ++gSampleIndex;
  return true;
}

// --- Minimal Strict Top-Level JSON Number Parser (post-validateJson) ---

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

static bool findTopLevelToken(std::string_view json,
                              std::string_view key,
                              std::string_view& outToken) noexcept {
  outToken = std::string_view{};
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
    if (rawKey == key) {
      outToken = json.substr(valStart, pos - valStart);
      return true;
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

static bool parseStrictUint32(std::string_view tok, std::uint32_t& out) noexcept {
  if (tok.empty() || tok.size() > 10U) {
    return false;
  }
  std::uint64_t val = 0ULL;
  for (char c : tok) {
    if (c < '0' || c > '9') {
      return false;
    }
    val = val * 10ULL + static_cast<std::uint64_t>(c - '0');
    if (val > 4294967295ULL) {
      return false;
    }
  }
  out = static_cast<std::uint32_t>(val);
  return true;
}

static bool parseStrictFloat(std::string_view tok, float& out) noexcept {
  if (tok.empty() || tok.size() >= 32U) {
    return false;
  }
  const char first = tok.front();
  if (!((first >= '0' && first <= '9') || first == '-')) {
    return false;
  }
  char buf[32]{};
  std::memcpy(buf, tok.data(), tok.size());
  buf[tok.size()] = '\0';
  char* endPtr = nullptr;
  const double v = std::strtod(buf, &endPtr);
  if (endPtr != buf + tok.size() || !std::isfinite(v)) {
    return false;
  }
  out = static_cast<float>(v);
  return true;
}

// --- Telemetry & Alarm Reporting ---

static void evaluateHighTempAlarm(float tempC) {
  if (!gHighTempAlarmActive && tempC >= gAlarmHighC) {
    gHighTempAlarmActive = true;
    char params[128]{};
    const int n = std::snprintf(
        params, sizeof(params),
        "{\"temperature\":%.2f,\"threshold\":%.2f,\"active\":true}",
        static_cast<double>(tempC), static_cast<double>(gAlarmHighC));
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(params)) {
      const Error err = client.reportEvent(
          "high_temperature",
          std::string_view(params, static_cast<std::size_t>(n)),
          kEventModelVersion);
      Serial.printf("[Sensor] high_temperature TRIGGERED temp=%.2f err=%u\n",
                    static_cast<double>(tempC), static_cast<unsigned>(err));
    }
  } else if (gHighTempAlarmActive && tempC <= (gAlarmHighC - kAlarmHysteresisC)) {
    gHighTempAlarmActive = false;
    char params[128]{};
    const int n = std::snprintf(
        params, sizeof(params),
        "{\"temperature\":%.2f,\"threshold\":%.2f,\"active\":false}",
        static_cast<double>(tempC), static_cast<double>(gAlarmHighC));
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(params)) {
      const Error err = client.reportEvent(
          "high_temperature",
          std::string_view(params, static_cast<std::size_t>(n)),
          kEventModelVersion);
      Serial.printf("[Sensor] high_temperature CLEARED temp=%.2f err=%u\n",
                    static_cast<double>(tempC), static_cast<unsigned>(err));
    }
  }
}

static void sampleAndReport() {
  float tempC = 0.0f;
  float humidityPct = 0.0f;
  if (!readSensorSample(tempC, humidityPct)) {
    Serial.println("[Sensor] Sensor sample failed; skipping report");
    return;
  }

  char payload[128]{};
  const int n = std::snprintf(
      payload, sizeof(payload),
      "{\"temperature\":%.2f,\"humidity\":%.1f}",
      static_cast<double>(tempC), static_cast<double>(humidityPct));
  if (n > 0 && static_cast<std::size_t>(n) < sizeof(payload)) {
    const Error err = client.reportProperty(std::string_view(payload, static_cast<std::size_t>(n)));
    Serial.printf("[Sensor] reportProperty temp=%.2f hum=%.1f err=%u\n",
                  static_cast<double>(tempC), static_cast<double>(humidityPct),
                  static_cast<unsigned>(err));
  }

  evaluateHighTempAlarm(tempC);
}

static void onPropertySet(const PropertySetEvent& event, void*) {
  if (validateJson(event.propertiesJson) != Error::Ok) {
    (void)client.replyPropertySet(event.requestId, ReplyStatus::Failed, "{}",
                                  "INVALID_JSON", "Malformed properties JSON");
    return;
  }

  std::string_view intervalTok;
  std::string_view alarmTok;
  const bool hasInterval = findTopLevelToken(event.propertiesJson, "report_interval_s", intervalTok);
  const bool hasAlarm = findTopLevelToken(event.propertiesJson, "temp_alarm_c", alarmTok);
  if (!hasInterval && !hasAlarm) {
    (void)client.replyPropertySet(event.requestId, ReplyStatus::Failed, "{}",
                                  "UNSUPPORTED_PROPERTY",
                                  "Supported keys: report_interval_s, temp_alarm_c");
    return;
  }

  std::uint32_t nextIntervalSec = static_cast<std::uint32_t>(gReportIntervalMs / 1000UL);
  if (hasInterval) {
    if (!parseStrictUint32(intervalTok, nextIntervalSec) ||
        nextIntervalSec < kMinIntervalSec || nextIntervalSec > kMaxIntervalSec) {
      (void)client.replyPropertySet(event.requestId, ReplyStatus::Failed, "{}",
                                    "INVALID_RANGE", "report_interval_s must be integer [5, 3600]");
      return;
    }
  }

  float nextAlarmC = gAlarmHighC;
  if (hasAlarm) {
    if (!parseStrictFloat(alarmTok, nextAlarmC) ||
        nextAlarmC < kMinAlarmTempC || nextAlarmC > kMaxAlarmTempC) {
      (void)client.replyPropertySet(event.requestId, ReplyStatus::Failed, "{}",
                                    "INVALID_RANGE", "temp_alarm_c must be number [-40, 125]");
      return;
    }
  }

  gReportIntervalMs = static_cast<unsigned long>(nextIntervalSec) * 1000UL;
  gAlarmHighC = nextAlarmC;

  char outJson[128]{};
  const int n = std::snprintf(
      outJson, sizeof(outJson),
      "{\"report_interval_s\":%lu,\"temp_alarm_c\":%.2f}",
      static_cast<unsigned long>(nextIntervalSec), static_cast<double>(gAlarmHighC));
  const std::string_view outView =
      (n > 0 && static_cast<std::size_t>(n) < sizeof(outJson))
          ? std::string_view(outJson, static_cast<std::size_t>(n))
          : std::string_view("{}");
  const Error err = client.replyPropertySet(event.requestId, ReplyStatus::Success, outView);
  Serial.printf("[Sensor] Config updated interval=%lus alarm=%.2fC replyErr=%u\n",
                static_cast<unsigned long>(nextIntervalSec), static_cast<double>(gAlarmHighC),
                static_cast<unsigned>(err));
}

static void onReady(void*) {
  Serial.println("[Sensor] Ready; starting periodic temperature & humidity reporting");
  gLastReportMs = millis() - gReportIntervalMs;
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[Sensor] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[Sensor] Booting temperature & humidity tutorial");

  // Production TLS: bind PEM root CA on private deployments or ESP8266 BearSSL.
  // client.setCACert(kRootCaPem);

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
  if ((nowMs - gLastReportMs) >= gReportIntervalMs) {
    gLastReportMs = nowMs;
    sampleAndReport();
  }
}
