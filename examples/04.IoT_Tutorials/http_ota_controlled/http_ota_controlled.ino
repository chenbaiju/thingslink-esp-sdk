/*
 * ThingsLink ESP SDK - IoT Tutorial: Controlled HTTPS OTA Preflight (ESP32 & ESP8266)
 *
 * Scope & Security Boundary:
 *   This example demonstrates lightweight Arduino controlled HTTPS OTA command handling,
 *   strict input validation, heap safety preflight, Ack-before-disconnect sequencing, and
 *   conditional flash protection (dry-run by default).
 *
 *   For production industrial deployments requiring cryptographic firmware signature
 *   verification and A/B dual-slot atomic rollback, use an ESP-IDF OTA bootloader flow.
 *
 * ESP8266 TLS Note:
 *   Call configTime(...) for NTP and client.setCACert(kRootCaPem) in production on ESP8266.
 *   Disconnecting MQTTS before starting HTTPS OTA frees BearSSL RAM before flashing.
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace thingslink::esp;

static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp_ota_demo_001";

static constexpr const char* kFirmwareVersion = "0.1.0";

#if defined(ARDUINO_ARCH_ESP8266)
static constexpr std::uint32_t kMinOtaFreeHeapBytes = 24576U;  // 24 KB minimum free heap
#else
static constexpr std::uint32_t kMinOtaFreeHeapBytes = 65536U;  // 64 KB minimum free heap
#endif

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);

struct PendingOtaJob {
  bool active{false};
  char commandId[37]{};
  char url[kMaxEndpointUrlBytes + 1]{};
  char version[32]{};
  char sha256[65]{};

  void clear() noexcept {
    active = false;
    std::memset(commandId, 0, sizeof(commandId));
    std::memset(url, 0, sizeof(url));
    std::memset(version, 0, sizeof(version));
    std::memset(sha256, 0, sizeof(sha256));
  }
};

static PendingOtaJob gOtaJob{};
static bool gDeviceInfoReported = false;

// --- Minimal Strict Top-Level JSON String Extractor (post-validateJson) ---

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

// Extracts an unescaped ASCII string value for a top-level key (rejects backslash escapes).
static bool extractTopLevelPlainString(std::string_view json,
                                       std::string_view expectedKey,
                                       char* outBuf,
                                       std::size_t outCap) noexcept {
  if (outBuf == nullptr || outCap == 0U) {
    return false;
  }
  outBuf[0] = '\0';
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
    if (rawKey == expectedKey) {
      const std::string_view val = json.substr(valStart, pos - valStart);
      if (val.size() < 2U || val.front() != '"' || val.back() != '"') {
        return false;
      }
      const std::string_view inner = val.substr(1U, val.size() - 2U);
      if (inner.find('\\') != std::string_view::npos || inner.size() >= outCap) {
        return false;
      }
      if (!inner.empty()) {
        std::memcpy(outBuf, inner.data(), inner.size());
      }
      outBuf[inner.size()] = '\0';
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

static bool isValidStrictOtaHttpsUrl(std::string_view url) noexcept {
  if (url.size() <= 8U || url.size() > kMaxEndpointUrlBytes) {
    return false;
  }
  if (url.substr(0, 8) != "https://") {
    return false;
  }
  ParsedHttpEndpoint ep{};
  if (parseApiBaseUrl(url, /*allowPlaintextHttp=*/false, ep) != Error::Ok) {
    return false;
  }
  return ep.basePath[0] == '/';
}

// --- Delayed Controlled OTA Execution ---

static void onDelayedOtaExecute(void*) {
  if (!gOtaJob.active) {
    return;
  }

#if defined(THINGSLINK_OTA_ALLOW_FLASH)
  // Disconnect MQTTS first so BearSSL / mbedTLS heap is freed before opening HTTPS OTA download.
  Serial.printf("[OTA] Live flash enabled: disconnecting MQTTS before HTTPS fetch v=%s\n",
                gOtaJob.version);
  client.disconnect();

  // Integrate your platform HTTPS updater + pinned PEM CA + streaming SHA-256 verification here:
  //   - ESP32:   <HTTPUpdate.h> + WiFiClientSecure::setCACert(kOtaRootCaPem) + Update.writeStream()
  //   - ESP8266: <ESP8266httpUpdate.h> + BearSSL::WiFiClientSecure::setTrustAnchors(&caCert)
  // Verify downloaded image SHA-256 equals gOtaJob.sha256 before committing & ESP.restart().
  Serial.println("[OTA] Integrate platform HTTPUpdate + PEM CA + SHA-256 check, then reboot.");
  gOtaJob.clear();
  (void)client.reconnect();
#else
  // Safe dry-run mode: confirm preflight succeeded without risking unconfigured flash partitions.
  Serial.printf("[OTA] DRY-RUN passed for version=%s (define THINGSLINK_OTA_ALLOW_FLASH and "
                "select an OTA partition table before live flashing)\n",
                gOtaJob.version);
  (void)client.replyCommand(
      gOtaJob.commandId, ReplyStatus::Success,
      "{\"dryRun\":true,\"preflight\":\"passed\",\"flashed\":false}");
  (void)client.reportRuntimeLog(
      LogLevel::Info, "ota", "dry_run_ok: define THINGSLINK_OTA_ALLOW_FLASH for live flash");
  gOtaJob.clear();
#endif
}

static void onCommand(const CommandEvent& event, void*) {
  if (event.commandKey != "ota_update") {
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "UNSUPPORTED_COMMAND", "Expected commandKey 'ota_update'");
    return;
  }
  if (gOtaJob.active) {
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "OTA_IN_PROGRESS", "An OTA preflight/update is already pending");
    return;
  }
  if (validateJson(event.inputJson) != Error::Ok) {
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "INVALID_JSON", "Malformed OTA command payload");
    return;
  }

  PendingOtaJob candidate{};
  if (!extractTopLevelPlainString(event.inputJson, "url", candidate.url, sizeof(candidate.url)) ||
      !isValidStrictOtaHttpsUrl(std::string_view(candidate.url))) {
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "INVALID_URL", "url must be strict https:// (<= 256 B, no query/creds)");
    return;
  }

  if (!extractTopLevelPlainString(event.inputJson, "version", candidate.version,
                                  sizeof(candidate.version)) ||
      !isValidModelVersion(std::string_view(candidate.version), kMaxEventModelVersionPart)) {
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "INVALID_VERSION", "version must be strict SemVer major.minor.patch");
    return;
  }
  if (std::string_view(candidate.version) == std::string_view(kFirmwareVersion)) {
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "VERSION_UNCHANGED", "Target version matches running firmware");
    return;
  }

  if (!extractTopLevelPlainString(event.inputJson, "sha256", candidate.sha256,
                                  sizeof(candidate.sha256)) ||
      !isValidAccessToken(std::string_view(candidate.sha256))) {
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "INVALID_SHA256", "sha256 must be 64 lowercase hex characters");
    return;
  }

  const std::uint32_t freeHeap = ESP.getFreeHeap();
  if (freeHeap < kMinOtaFreeHeapBytes) {
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "LOW_HEAP", "Insufficient free heap for safe HTTPS OTA");
    return;
  }

  const std::size_t idLen =
      (event.commandId.size() < sizeof(candidate.commandId) - 1U)
          ? event.commandId.size()
          : (sizeof(candidate.commandId) - 1U);
  std::memcpy(candidate.commandId, event.commandId.data(), idLen);
  candidate.commandId[idLen] = '\0';
  candidate.active = true;
  gOtaJob = candidate;

  // Send ACK + runtime log first, then execute after 1500 ms so QoS 1 frames flush cleanly.
  (void)client.replyCommand(event.commandId, ReplyStatus::Ack, "{\"stage\":\"preflight_ok\"}");
  (void)client.reportRuntimeLog(LogLevel::Info, "ota", "preflight_ok");
  const Error delayErr = client.executeDelayed(1500ULL, onDelayedOtaExecute);
  if (delayErr != Error::Ok) {
    gOtaJob.clear();
    (void)client.replyCommand(event.commandId, ReplyStatus::Failed, "{}",
                              "QUEUE_FULL", "Failed to schedule delayed OTA execution");
  }
}

static void onReady(void*) {
  Serial.printf("[OTA] Ready (running fw=%s, freeHeap=%lu B)\n",
                kFirmwareVersion, static_cast<unsigned long>(ESP.getFreeHeap()));
  if (!gDeviceInfoReported) {
    if (client.reportDeviceInfo(kFirmwareVersion) == Error::Ok) {
      gDeviceInfoReported = true;
    }
  }
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[OTA] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[OTA] Controlled HTTPS OTA preflight tutorial booted");

  // Production TLS: call client.setCACert(kRootCaPem) on private deployments or ESP8266.
  // client.setCACert(kRootCaPem);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onReady(onReady);
  client.onCommand(onCommand);
  client.onError(onError);
}

void loop() {
  client.loop();
}
