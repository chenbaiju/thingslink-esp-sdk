#include "ThingsLinkBLEProvisioning.h"

#include "ThingsLinkProtocol.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#if defined(ARDUINO_ARCH_ESP32)
#include <Arduino.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_timer.h>
#include <nvs_flash.h>
#if THINGSLINK_HAS_BLE_PROVISIONING
#include <esp_bt.h>
#include <esp_wifi_types.h>
#if !__has_include(<esp32-hal-alloc-ble-mem.h>)
extern "C" bool btInUse(void) {
  return true;
}
#endif
#endif
#endif

#if defined(__GNUC__) || defined(__clang__)
#define THINGSLINK_BLE_NOINLINE __attribute__((noinline))
#else
#define THINGSLINK_BLE_NOINLINE
#endif

namespace thingslink::esp {
namespace {

inline bool isAsciiWs(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

inline void skipAsciiWs(std::string_view sv, std::size_t& pos) noexcept {
  while (pos < sv.size() && isAsciiWs(sv[pos])) {
    ++pos;
  }
}

inline char asciiLower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline char asciiUpper(char c) noexcept {
  return (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
}

inline bool isHexChar(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

inline int hexVal(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

inline bool isVisibleNonWsAscii(unsigned char c) noexcept {
  return c >= 0x21U && c <= 0x7EU;
}

inline bool equalsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (asciiLower(a[i]) != asciiLower(b[i])) {
      return false;
    }
  }
  return true;
}

void copyBounded(char* dst, std::size_t cap, std::string_view src) noexcept {
  if (dst == nullptr || cap == 0U) {
    return;
  }
  const std::size_t n = (src.size() < cap - 1U) ? src.size() : (cap - 1U);
  if (n > 0U) {
    std::memcpy(dst, src.data(), n);
  }
  dst[n] = '\0';
}

struct JsonWriter {
  char* dst{nullptr};
  std::size_t cap{0U};
  std::size_t len{0U};
  bool overflow{false};

  JsonWriter(char* buf, std::size_t bufCap) noexcept : dst(buf), cap(bufCap) {
    if (dst != nullptr && cap > 0U) {
      dst[0] = '\0';
    }
  }

  void put(char c) noexcept {
    if (overflow || dst == nullptr || len + 1U >= cap) {
      overflow = true;
      return;
    }
    dst[len++] = c;
    dst[len] = '\0';
  }

  void appendRaw(std::string_view sv) noexcept {
    if (overflow || dst == nullptr || sv.size() >= cap - len) {
      overflow = true;
      return;
    }
    if (!sv.empty()) {
      std::memcpy(dst + len, sv.data(), sv.size());
      len += sv.size();
    }
    dst[len] = '\0';
  }

  void appendQuotedString(std::string_view sv) noexcept {
    if (overflow || dst == nullptr || cap <= len + 2U) {
      overflow = true;
      return;
    }
    std::size_t escLen = 0U;
    const Error err = escapeJsonString(sv, dst + len, cap - len, &escLen);
    if (err != Error::Ok) {
      overflow = true;
      return;
    }
    len += escLen;
    dst[len] = '\0';
  }
};

void writeStaticErrorJson(const char* errorCode,
                          char* outJson,
                          std::size_t outCap,
                          std::size_t& outLen) noexcept {
  outLen = 0U;
  if (outJson == nullptr || outCap == 0U) {
    return;
  }
  JsonWriter w(outJson, outCap);
  w.appendRaw("{\"ok\":false,\"error\":\"");
  w.appendRaw(errorCode != nullptr ? std::string_view(errorCode) : std::string_view("internal_error"));
  w.appendRaw("\"}");
  if (w.overflow) {
    outJson[0] = '\0';
    outLen = 0U;
    return;
  }
  outLen = w.len;
}

bool parseHex4(std::string_view sv, std::size_t pos, std::uint32_t& out) noexcept {
  if (pos + 4U > sv.size()) {
    return false;
  }
  std::uint32_t v = 0U;
  for (std::size_t i = 0; i < 4U; ++i) {
    const int d = hexVal(sv[pos + i]);
    if (d < 0) {
      return false;
    }
    v = (v << 4) | static_cast<std::uint32_t>(d);
  }
  out = v;
  return true;
}

bool appendUtf8Codepoint(std::uint32_t cp, char* out, std::size_t maxLen, std::size_t& len) noexcept {
  if (cp <= 0x7FU) {
    if (len + 1U > maxLen) return false;
    out[len++] = static_cast<char>(cp);
    return true;
  }
  if (cp <= 0x7FFU) {
    if (len + 2U > maxLen) return false;
    out[len++] = static_cast<char>(0xC0U | (cp >> 6));
    out[len++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  if (cp <= 0xFFFFU) {
    if (len + 3U > maxLen) return false;
    out[len++] = static_cast<char>(0xE0U | (cp >> 12));
    out[len++] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
    out[len++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  if (cp <= 0x10FFFFU) {
    if (len + 4U > maxLen) return false;
    out[len++] = static_cast<char>(0xF0U | (cp >> 18));
    out[len++] = static_cast<char>(0x80U | ((cp >> 12) & 0x3FU));
    out[len++] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
    out[len++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  return false;
}

// Decodes a validated RFC 8259 JSON string token starting at sv[pos] == '"'.
bool decodeValidatedJsonString(std::string_view sv,
                               std::size_t& pos,
                               char* out,
                               std::size_t outCap,
                               std::size_t& outLen) noexcept {
  outLen = 0U;
  if (out != nullptr && outCap > 0U) {
    out[0] = '\0';
  }
  if (pos >= sv.size() || sv[pos] != '"' || out == nullptr || outCap == 0U) {
    return false;
  }
  ++pos;
  const std::size_t maxChars = outCap - 1U;
  while (pos < sv.size()) {
    const char c = sv[pos++];
    if (c == '"') {
      out[outLen] = '\0';
      return true;
    }
    if (c == '\\') {
      if (pos >= sv.size()) return false;
      const char esc = sv[pos++];
      std::uint32_t cp = 0U;
      switch (esc) {
        case '"': cp = '"'; break;
        case '\\': cp = '\\'; break;
        case '/': cp = '/'; break;
        case 'b': cp = 0x08U; break;
        case 'f': cp = 0x0CU; break;
        case 'n': cp = 0x0AU; break;
        case 'r': cp = 0x0DU; break;
        case 't': cp = 0x09U; break;
        case 'u': {
          std::uint32_t u1 = 0U;
          if (!parseHex4(sv, pos, u1)) return false;
          pos += 4U;
          if (u1 >= 0xD800U && u1 <= 0xDBFFU) {
            if (pos + 6U > sv.size() || sv[pos] != '\\' || sv[pos + 1U] != 'u') {
              return false;
            }
            pos += 2U;
            std::uint32_t u2 = 0U;
            if (!parseHex4(sv, pos, u2) || u2 < 0xDC00U || u2 > 0xDFFFU) {
              return false;
            }
            pos += 4U;
            cp = 0x10000U + ((u1 - 0xD800U) << 10) + (u2 - 0xDC00U);
          } else {
            cp = u1;
          }
          break;
        }
        default:
          return false;
      }
      if (!appendUtf8Codepoint(cp, out, maxChars, outLen)) {
        return false;
      }
    } else {
      if (outLen >= maxChars) {
        return false;
      }
      out[outLen++] = c;
    }
  }
  return false;
}

bool skipValidatedJsonValue(std::string_view sv, std::size_t& pos) noexcept {
  skipAsciiWs(sv, pos);
  if (pos >= sv.size()) {
    return false;
  }
  const char c = sv[pos];
  if (c == '"') {
    ++pos;
    while (pos < sv.size()) {
      const char ch = sv[pos++];
      if (ch == '\\') {
        if (pos >= sv.size()) return false;
        ++pos;
      } else if (ch == '"') {
        return true;
      }
    }
    return false;
  }
  if (c == '{' || c == '[') {
    std::size_t depth = 0U;
    bool inStr = false;
    while (pos < sv.size()) {
      const char ch = sv[pos++];
      if (inStr) {
        if (ch == '\\') {
          if (pos >= sv.size()) return false;
          ++pos;
        } else if (ch == '"') {
          inStr = false;
        }
      } else {
        if (ch == '"') {
          inStr = true;
        } else if (ch == '{' || ch == '[') {
          ++depth;
        } else if (ch == '}' || ch == ']') {
          if (depth == 0U) return false;
          --depth;
          if (depth == 0U) return true;
        }
      }
    }
    return false;
  }
  while (pos < sv.size()) {
    const char ch = sv[pos];
    if (ch == ',' || ch == '}' || ch == ']' || isAsciiWs(ch)) {
      break;
    }
    ++pos;
  }
  return true;
}

bool parseStrictUint64Token(std::string_view token, std::uint64_t& outVal) noexcept {
  outVal = 0ULL;
  if (token.empty()) {
    return false;
  }
  if (token.size() > 1U && token[0] == '0') {
    return false;
  }
  std::uint64_t acc = 0ULL;
  for (std::size_t i = 0; i < token.size(); ++i) {
    const char c = token[i];
    if (c < '0' || c > '9') {
      return false;  // Rejects '-', '.', 'e', 'E', '+', whitespace.
    }
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (acc > (std::numeric_limits<std::uint64_t>::max() - digit) / 10ULL) {
      return false;
    }
    acc = acc * 10ULL + digit;
  }
  outVal = acc;
  return true;
}

const char* provisioningModeString(const ThingsLinkMQTT* client) noexcept {
  if (client == nullptr) {
    return "unconfigured";
  }
  switch (client->provisioningMode()) {
    case ProvisioningMode::DirectV2:
    case ProvisioningMode::DirectLegacy:
      return "direct_v2";
    case ProvisioningMode::ProjectCertificate:
      return "project_certificate";
    case ProvisioningMode::ProductSecret:
      return "product_secret";
    case ProvisioningMode::None:
    default:
      return "unconfigured";
  }
}

}  // namespace

// --- Pure C++17 Validators & Custom Endpoint Handlers ---

bool validateBlePop(std::string_view pop) noexcept {
  if (pop.size() < kMinBlePopBytes || pop.size() > kMaxBlePopBytes) {
    return false;
  }
  bool allSame = true;
  const unsigned char first = static_cast<unsigned char>(pop[0]);
  for (std::size_t i = 0; i < pop.size(); ++i) {
    const unsigned char b = static_cast<unsigned char>(pop[i]);
    if (!isVisibleNonWsAscii(b)) {
      return false;
    }
    if (b != first) {
      allSame = false;
    }
  }
  if (allSame) {
    return false;
  }
  static constexpr const char* kWeakBlacklist[] = {
      "abcd1234",
      "12345678",
      "123456789",
      "00000000",
      "11111111",
      "password",
      "thingslink",
      "esp32pop",
  };
  for (const char* weak : kWeakBlacklist) {
    if (equalsIgnoreCaseAscii(pop, std::string_view(weak))) {
      return false;
    }
  }
  return true;
}

bool isValidBleServiceUuid(const std::uint8_t uuid[16]) noexcept {
  if (uuid == nullptr) {
    return false;
  }
  for (std::size_t i = 0; i < 16U; ++i) {
    if (uuid[i] != 0U) {
      return true;
    }
  }
  return false;
}

void bleUuidBigEndianToLittleEndian(const std::uint8_t bigEndian[16],
                                    std::uint8_t outLittleEndian[16]) noexcept {
  if (bigEndian == nullptr || outLittleEndian == nullptr) {
    return;
  }
  for (std::size_t i = 0; i < 16U; ++i) {
    outLittleEndian[i] = bigEndian[15U - i];
  }
}

Error buildBleServiceName(std::string_view prefix,
                          std::string_view instanceId6,
                          char* out,
                          std::size_t outCap) noexcept {
  if (out != nullptr && outCap > 0U) {
    out[0] = '\0';
  }
  if (instanceId6.size() != 6U) {
    return Error::InvalidArgument;
  }
  for (std::size_t i = 0; i < 6U; ++i) {
    if (!isHexChar(instanceId6[i])) {
      return Error::InvalidArgument;
    }
  }
  const std::string_view effPrefix = prefix.empty() ? std::string_view("TL") : prefix;
  for (std::size_t i = 0; i < effPrefix.size(); ++i) {
    const char c = effPrefix[i];
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) {
      return Error::InvalidArgument;
    }
  }
  const bool needsSep = (effPrefix.back() != '_' && effPrefix.back() != '-');
  const std::size_t totalLen = effPrefix.size() + (needsSep ? 1U : 0U) + 6U;
  if (totalLen > kMaxBleServiceNameBytes) {
    return Error::TooLarge;
  }
  if (out == nullptr || outCap < totalLen + 1U) {
    return Error::BufferTooSmall;
  }
  std::size_t pos = 0U;
  std::memcpy(out, effPrefix.data(), effPrefix.size());
  pos += effPrefix.size();
  if (needsSep) {
    out[pos++] = '_';
  }
  for (std::size_t i = 0; i < 6U; ++i) {
    out[pos++] = asciiUpper(instanceId6[i]);
  }
  out[pos] = '\0';
  return Error::Ok;
}

THINGSLINK_BLE_NOINLINE bool handleBleDeviceInfoRequest(std::string_view reqBody,
                                                        const BleDeviceInfoView& info,
                                                        char* outJson,
                                                        std::size_t outCap,
                                                        std::size_t& outLen) noexcept {
  outLen = 0U;
  if (outJson == nullptr || outCap == 0U) {
    return false;
  }
  if (reqBody.size() > kMaxBleDeviceInfoReqBytes) {
    writeStaticErrorJson("invalid_request", outJson, outCap, outLen);
    return false;
  }

  std::size_t pos = 0U;
  skipAsciiWs(reqBody, pos);
  if (pos < reqBody.size()) {
    if (reqBody[pos] != '{') {
      writeStaticErrorJson("invalid_request", outJson, outCap, outLen);
      return false;
    }
    ++pos;
    skipAsciiWs(reqBody, pos);
    if (pos >= reqBody.size() || reqBody[pos] != '}') {
      writeStaticErrorJson("invalid_request", outJson, outCap, outLen);
      return false;
    }
    ++pos;
    skipAsciiWs(reqBody, pos);
    if (pos != reqBody.size()) {
      writeStaticErrorJson("invalid_request", outJson, outCap, outLen);
      return false;
    }
  }

  // Strict 5-field allowlist matching THINGSLINK_BLE_PROV_SPEC.md section 3.1.
  const std::size_t effCap =
      (outCap < kMaxBleDeviceInfoRespBytes + 1U) ? outCap : (kMaxBleDeviceInfoRespBytes + 1U);
  JsonWriter w(outJson, effCap);
  w.appendRaw("{\"profile_version\":\"1.0\",\"device_key\":");
  w.appendQuotedString(info.deviceKey);
  w.appendRaw(",\"instance_id\":");
  w.appendQuotedString(info.instanceId);
  w.appendRaw(",\"chip_family\":");
  w.appendQuotedString(info.chipFamily);
  w.appendRaw(",\"provisioning_mode\":");
  w.appendQuotedString(info.provisioningMode.empty() ? std::string_view("unconfigured")
                                                     : info.provisioningMode);
  w.put('}');
  if (w.overflow) {
    writeStaticErrorJson("internal_error", outJson, outCap, outLen);
    return false;
  }
  outLen = w.len;
  return true;
}

THINGSLINK_BLE_NOINLINE bool handleBleClaimContextRequest(std::string_view reqBody,
                                                          std::string_view expectedProjectCode,
                                                          BleClaimContext& outCtx,
                                                          char* outJson,
                                                          std::size_t outCap,
                                                          std::size_t& outLen) noexcept {
  outCtx.clear();
  outLen = 0U;
  if (outJson == nullptr || outCap == 0U) {
    return false;
  }

  auto reject = [&](const char* code) noexcept -> bool {
    outCtx.clear();
    writeStaticErrorJson(code, outJson, outCap, outLen);
    return false;
  };

  if (reqBody.empty()) {
    return reject("invalid_json");
  }
  if (reqBody.size() > kMaxBleClaimReqBytes) {
    return reject("payload_too_large");
  }
  if (validateJson(reqBody) != Error::Ok) {
    return reject("invalid_json");
  }

  std::size_t pos = 0U;
  skipAsciiWs(reqBody, pos);
  if (pos >= reqBody.size() || reqBody[pos] != '{') {
    return reject("invalid_json");
  }
  ++pos;
  skipAsciiWs(reqBody, pos);
  if (pos < reqBody.size() && reqBody[pos] == '}') {
    return reject("invalid_field");
  }

  bool hasSchemaVersion = false;
  bool hasClaimToken = false;
  bool hasBindingNonce = false;

  for (;;) {
    skipAsciiWs(reqBody, pos);
    char keyBuf[32]{};
    std::size_t keyLen = 0U;
    if (!decodeValidatedJsonString(reqBody, pos, keyBuf, sizeof(keyBuf), keyLen)) {
      // Key longer than 31 bytes cannot be any valid allowlisted field name.
      return reject("unknown_field");
    }
    const std::string_view key(keyBuf, keyLen);

    skipAsciiWs(reqBody, pos);
    if (pos >= reqBody.size() || reqBody[pos] != ':') {
      return reject("invalid_json");
    }
    ++pos;
    skipAsciiWs(reqBody, pos);
    if (pos >= reqBody.size()) {
      return reject("invalid_json");
    }

    if (key == "schema_version") {
      if (reqBody[pos] != '"') {
        return reject("invalid_field");
      }
      std::size_t vLen = 0U;
      if (!decodeValidatedJsonString(reqBody, pos, outCtx.schemaVersion,
                                     sizeof(outCtx.schemaVersion), vLen)) {
        return reject("unsupported_version");
      }
      if (std::string_view(outCtx.schemaVersion, vLen) != "1.0") {
        return reject("unsupported_version");
      }
      hasSchemaVersion = true;
    } else if (key == "claim_token") {
      if (reqBody[pos] != '"') {
        return reject("invalid_field");
      }
      std::size_t vLen = 0U;
      if (!decodeValidatedJsonString(reqBody, pos, outCtx.claimToken,
                                     sizeof(outCtx.claimToken), vLen) ||
          vLen == 0U || vLen > 128U) {
        return reject("invalid_field");
      }
      for (std::size_t i = 0; i < vLen; ++i) {
        if (!isVisibleNonWsAscii(static_cast<unsigned char>(outCtx.claimToken[i]))) {
          return reject("invalid_field");
        }
      }
      hasClaimToken = true;
    } else if (key == "project_code") {
      if (reqBody[pos] != '"') {
        return reject("invalid_field");
      }
      std::size_t vLen = 0U;
      if (!decodeValidatedJsonString(reqBody, pos, outCtx.projectCode,
                                     sizeof(outCtx.projectCode), vLen) ||
          !isValidIdentifier(std::string_view(outCtx.projectCode, vLen))) {
        return reject("invalid_field");
      }
      if (!expectedProjectCode.empty() &&
          std::string_view(outCtx.projectCode, vLen) != expectedProjectCode) {
        return reject("project_mismatch");
      }
    } else if (key == "binding_nonce") {
      if (reqBody[pos] != '"') {
        return reject("invalid_field");
      }
      std::size_t vLen = 0U;
      if (!decodeValidatedJsonString(reqBody, pos, outCtx.bindingNonce,
                                     sizeof(outCtx.bindingNonce), vLen) ||
          vLen < 16U || vLen > 64U) {
        return reject("invalid_field");
      }
      for (std::size_t i = 0; i < vLen; ++i) {
        if (!isHexChar(outCtx.bindingNonce[i])) {
          return reject("invalid_field");
        }
      }
      hasBindingNonce = true;
    } else if (key == "expires_at_ms") {
      const std::size_t valStart = pos;
      if (!skipValidatedJsonValue(reqBody, pos)) {
        return reject("invalid_json");
      }
      const std::string_view numSlice = reqBody.substr(valStart, pos - valStart);
      std::uint64_t parsedMs = 0ULL;
      if (!parseStrictUint64Token(numSlice, parsedMs)) {
        return reject("invalid_field");
      }
      outCtx.hasExpiresAtMs = true;
      outCtx.expiresAtMs = parsedMs;
    } else {
      return reject("unknown_field");
    }

    skipAsciiWs(reqBody, pos);
    if (pos < reqBody.size() && reqBody[pos] == ',') {
      ++pos;
      continue;
    }
    if (pos < reqBody.size() && reqBody[pos] == '}') {
      ++pos;
      break;
    }
    return reject("invalid_json");
  }

  if (!hasSchemaVersion) {
    return reject("invalid_field");
  }
  if (!hasClaimToken && !hasBindingNonce) {
    return reject("missing_claim_fields");
  }

  // Accepted response strictly never echoes claim_token.
  static constexpr std::string_view kAcceptedJson =
      "{\"ok\":true,\"schema_version\":\"1.0\",\"accepted\":true}";
  if (outCap < kAcceptedJson.size() + 1U) {
    return reject("internal_error");
  }
  std::memcpy(outJson, kAcceptedJson.data(), kAcceptedJson.size());
  outJson[kAcceptedJson.size()] = '\0';
  outLen = kAcceptedJson.size();
  return true;
}

// --- ESP32 Native Platform Adapter ---

#if defined(ARDUINO_ARCH_ESP32)

Esp32BleProvisioningPlatform::~Esp32BleProvisioningPlatform() noexcept {
  stopBleProvisioning();
#if THINGSLINK_HAS_BLE_PROVISIONING
  if (deinitSem_ != nullptr) {
    vSemaphoreDelete(deinitSem_);
    deinitSem_ = nullptr;
  }
  if (mutex_ != nullptr) {
    vSemaphoreDelete(mutex_);
    mutex_ = nullptr;
  }
  epScratchClaim_.clear();
  secureZero(epRespBuf_, sizeof(epRespBuf_));
#endif
}

bool Esp32BleProvisioningPlatform::isSupported() const noexcept {
#if THINGSLINK_HAS_BLE_PROVISIONING
  return true;
#else
  return false;
#endif
}

std::uint64_t Esp32BleProvisioningPlatform::monotonicMs() noexcept {
  const std::int64_t us = esp_timer_get_time();
  return (us > 0) ? (static_cast<std::uint64_t>(us) / 1000ULL) : 0ULL;
}

bool Esp32BleProvisioningPlatform::getInstanceId(char* out, std::size_t cap) noexcept {
  if (out == nullptr || cap < 7U) {
    return false;
  }
  std::uint8_t mac[6]{};
  if (esp_efuse_mac_get_default(mac) != ESP_OK) {
    return false;
  }
  std::snprintf(out, cap, "%02X%02X%02X",
                static_cast<unsigned>(mac[3]),
                static_cast<unsigned>(mac[4]),
                static_cast<unsigned>(mac[5]));
  return true;
}

const char* Esp32BleProvisioningPlatform::getChipFamily() const noexcept {
#if defined(CONFIG_IDF_TARGET_ESP32S3)
  return "esp32s3";
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
  return "esp32c3";
#elif defined(CONFIG_IDF_TARGET_ESP32C5)
  return "esp32c5";
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
  return "esp32c6";
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
  return "esp32s2";
#else
  return "esp32";
#endif
}

void Esp32BleProvisioningPlatform::log(LogLevel, const char* msg) noexcept {
  if (msg != nullptr) {
    Serial.println(msg);
  }
}

#if THINGSLINK_HAS_BLE_PROVISIONING

bool Esp32BleProvisioningPlatform::ensureMutex() noexcept {
  if (mutex_ == nullptr) {
    mutex_ = xSemaphoreCreateMutex();
  }
  if (deinitSem_ == nullptr) {
    deinitSem_ = xSemaphoreCreateBinary();
  }
  return mutex_ != nullptr && deinitSem_ != nullptr;
}

BlePlatformEvent* Esp32BleProvisioningPlatform::reserveEventSlotLocked() noexcept {
  if (queueCount_ >= kEventQueueSlots) {
    return nullptr;
  }
  const std::size_t tail = (queueHead_ + queueCount_) % kEventQueueSlots;
  eventQueue_[tail].clear();
  return &eventQueue_[tail];
}

void Esp32BleProvisioningPlatform::commitEventSlotLocked() noexcept {
  if (queueCount_ < kEventQueueSlots) {
    ++queueCount_;
  }
}

void Esp32BleProvisioningPlatform::clearQueueLocked() noexcept {
  for (std::size_t i = 0; i < kEventQueueSlots; ++i) {
    eventQueue_[i].clear();
  }
  queueHead_ = 0U;
  queueCount_ = 0U;
}

void Esp32BleProvisioningPlatform::handleProvEvent(int event, void* eventData) noexcept {
  if (mutex_ == nullptr) {
    return;
  }
  if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
    return;
  }

#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  const auto ev = static_cast<network_prov_cb_event_t>(event);
  if (ev == NETWORK_PROV_START) {
    if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
      slot->type = BlePlatformEventType::Started;
      commitEventSlotLocked();
    }
  } else if (ev == NETWORK_PROV_WIFI_CRED_RECV) {
    const auto* sta = static_cast<const wifi_sta_config_t*>(eventData);
    if (sta != nullptr) {
      if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
        slot->type = BlePlatformEventType::WifiCredRecv;
        std::size_t ssidLen = 0U;
        while (ssidLen < sizeof(sta->ssid) && sta->ssid[ssidLen] != 0U) {
          ++ssidLen;
        }
        std::size_t passLen = 0U;
        while (passLen < sizeof(sta->password) && sta->password[passLen] != 0U) {
          ++passLen;
        }
        copyBounded(slot->wifiCreds.ssid, sizeof(slot->wifiCreds.ssid),
                    std::string_view(reinterpret_cast<const char*>(sta->ssid), ssidLen));
        copyBounded(slot->wifiCreds.password, sizeof(slot->wifiCreds.password),
                    std::string_view(reinterpret_cast<const char*>(sta->password), passLen));
        commitEventSlotLocked();
      }
    }
  } else if (ev == NETWORK_PROV_WIFI_CRED_FAIL) {
    int reason = 0;
    if (eventData != nullptr) {
      reason = static_cast<int>(*static_cast<const network_prov_wifi_sta_fail_reason_t*>(eventData));
    }
    if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
      slot->type = BlePlatformEventType::WifiCredFail;
      slot->reasonCode = reason;
      commitEventSlotLocked();
    }
  } else if (ev == NETWORK_PROV_WIFI_CRED_SUCCESS) {
    if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
      slot->type = BlePlatformEventType::WifiCredSuccess;
      commitEventSlotLocked();
    }
  } else if (ev == NETWORK_PROV_END) {
    // Do not enqueue Ended yet: Arduino-ESP32 WiFiGeneric::_arduino_event_cb runs
    // network_prov_mgr_deinit() on NETWORK_PROV_EVENT/NETWORK_PROV_END on sys_evt right after
    // this callback. Wait for provEndEventHandler() after deinit finishes so there is zero
    // concurrent double-deinit or premature esp_bt_mem_release().
    endSignaled_ = true;
  } else if (ev == NETWORK_PROV_DEINIT) {
    sawDeinitCb_ = true;
  }
#else
  const auto ev = static_cast<wifi_prov_cb_event_t>(event);
  if (ev == WIFI_PROV_START) {
    if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
      slot->type = BlePlatformEventType::Started;
      commitEventSlotLocked();
    }
  } else if (ev == WIFI_PROV_CRED_RECV) {
    const auto* sta = static_cast<const wifi_sta_config_t*>(eventData);
    if (sta != nullptr) {
      if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
        slot->type = BlePlatformEventType::WifiCredRecv;
        std::size_t ssidLen = 0U;
        while (ssidLen < sizeof(sta->ssid) && sta->ssid[ssidLen] != 0U) {
          ++ssidLen;
        }
        std::size_t passLen = 0U;
        while (passLen < sizeof(sta->password) && sta->password[passLen] != 0U) {
          ++passLen;
        }
        copyBounded(slot->wifiCreds.ssid, sizeof(slot->wifiCreds.ssid),
                    std::string_view(reinterpret_cast<const char*>(sta->ssid), ssidLen));
        copyBounded(slot->wifiCreds.password, sizeof(slot->wifiCreds.password),
                    std::string_view(reinterpret_cast<const char*>(sta->password), passLen));
        commitEventSlotLocked();
      }
    }
  } else if (ev == WIFI_PROV_CRED_FAIL) {
    int reason = 0;
    if (eventData != nullptr) {
      reason = static_cast<int>(*static_cast<const wifi_prov_sta_fail_reason_t*>(eventData));
    }
    if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
      slot->type = BlePlatformEventType::WifiCredFail;
      slot->reasonCode = reason;
      commitEventSlotLocked();
    }
  } else if (ev == WIFI_PROV_CRED_SUCCESS) {
    if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
      slot->type = BlePlatformEventType::WifiCredSuccess;
      commitEventSlotLocked();
    }
  } else if (ev == WIFI_PROV_END) {
    endSignaled_ = true;
  } else if (ev == WIFI_PROV_DEINIT) {
    sawDeinitCb_ = true;
  }
#endif

  xSemaphoreGive(mutex_);
}

void Esp32BleProvisioningPlatform::provEndEventHandler(void* arg,
                                                       esp_event_base_t,
                                                       std::int32_t,
                                                       void*) noexcept {
  auto* self = static_cast<Esp32BleProvisioningPlatform*>(arg);
  if (self != nullptr) {
    self->handleProvEndEvent();
  }
}

void Esp32BleProvisioningPlatform::handleProvEndEvent() noexcept {
  // Runs on the default esp_event task (sys_evt) strictly AFTER Arduino WiFiGeneric's
  // ESP_EVENT_ANY_ID handler has returned from network_prov_mgr_deinit() / wifi_prov_mgr_deinit().
  bool alreadyDeinited = false;
  if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    alreadyDeinited = sawDeinitCb_;
    xSemaphoreGive(mutex_);
  }
  if (!alreadyDeinited) {
    // Fallback for non-Arduino or future cores whose event handler does not auto-deinit on END.
    // Single-threaded on sys_evt, so zero concurrent double-deinit race.
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    network_prov_mgr_deinit();
#else
    wifi_prov_mgr_deinit();
#endif
  }

  if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    mgrInitialized_ = false;
    active_ = false;
    endSignaled_ = true;
    if (BlePlatformEvent* slot = reserveEventSlotLocked()) {
      slot->type = BlePlatformEventType::Ended;
      slot->btMemoryReleased = btMemoryReleased_;
      commitEventSlotLocked();
    } else if (queueCount_ > 0U) {
      // Ensure terminal Ended event is never dropped when queue is full.
      const std::size_t last = (queueHead_ + queueCount_ - 1U) % kEventQueueSlots;
      eventQueue_[last].clear();
      eventQueue_[last].type = BlePlatformEventType::Ended;
      eventQueue_[last].btMemoryReleased = btMemoryReleased_;
    }
    xSemaphoreGive(mutex_);
  }

  if (deinitSem_ != nullptr) {
    xSemaphoreGive(deinitSem_);
  }
}

void Esp32BleProvisioningPlatform::unregisterProvEndHandler() noexcept {
  if (provEventHandle_ == nullptr) {
    return;
  }
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  (void)esp_event_handler_instance_unregister(NETWORK_PROV_EVENT, NETWORK_PROV_END,
                                              provEventHandle_);
#else
  (void)esp_event_handler_instance_unregister(WIFI_PROV_EVENT, WIFI_PROV_END, provEventHandle_);
#endif
  provEventHandle_ = nullptr;
}

#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
void Esp32BleProvisioningPlatform::provAppEventCb(void* userData,
                                                  network_prov_cb_event_t event,
                                                  void* eventData) noexcept {
  auto* self = static_cast<Esp32BleProvisioningPlatform*>(userData);
  if (self != nullptr) {
    self->handleProvEvent(static_cast<int>(event), eventData);
  }
}
#else
void Esp32BleProvisioningPlatform::provAppEventCb(void* userData,
                                                  wifi_prov_cb_event_t event,
                                                  void* eventData) noexcept {
  auto* self = static_cast<Esp32BleProvisioningPlatform*>(userData);
  if (self != nullptr) {
    self->handleProvEvent(static_cast<int>(event), eventData);
  }
}
#endif

esp_err_t Esp32BleProvisioningPlatform::deviceInfoEndpointHandler(std::uint32_t,
                                                                  const std::uint8_t* inbuf,
                                                                  ssize_t inlen,
                                                                  std::uint8_t** outbuf,
                                                                  ssize_t* outlen,
                                                                  void* privData) noexcept {
  if (outbuf == nullptr || outlen == nullptr) {
    return ESP_ERR_INVALID_ARG;
  }
  *outbuf = nullptr;
  *outlen = 0;
  auto* self = static_cast<Esp32BleProvisioningPlatform*>(privData);
  if (self == nullptr || self->mutex_ == nullptr) {
    return ESP_FAIL;
  }
  if (xSemaphoreTake(self->mutex_, portMAX_DELAY) != pdTRUE) {
    return ESP_FAIL;
  }

  const std::string_view req =
      (inbuf != nullptr && inlen > 0)
          ? std::string_view(reinterpret_cast<const char*>(inbuf), static_cast<std::size_t>(inlen))
          : std::string_view{};
  std::size_t respLen = 0U;
  if (self->hooks_.onDeviceInfo != nullptr) {
    self->hooks_.onDeviceInfo(req, self->epRespBuf_, sizeof(self->epRespBuf_), respLen,
                              self->hooks_.ctx);
  } else {
    writeStaticErrorJson("internal_error", self->epRespBuf_, sizeof(self->epRespBuf_), respLen);
  }

  std::uint8_t* allocBuf = nullptr;
  if (respLen > 0U) {
    allocBuf = static_cast<std::uint8_t*>(std::malloc(respLen));
    if (allocBuf == nullptr) {
      secureZero(self->epRespBuf_, sizeof(self->epRespBuf_));
      xSemaphoreGive(self->mutex_);
      return ESP_ERR_NO_MEM;
    }
    std::memcpy(allocBuf, self->epRespBuf_, respLen);
  }
  secureZero(self->epRespBuf_, sizeof(self->epRespBuf_));
  xSemaphoreGive(self->mutex_);

  *outbuf = allocBuf;
  *outlen = static_cast<ssize_t>(respLen);
  return ESP_OK;
}

esp_err_t Esp32BleProvisioningPlatform::claimContextEndpointHandler(std::uint32_t,
                                                                    const std::uint8_t* inbuf,
                                                                    ssize_t inlen,
                                                                    std::uint8_t** outbuf,
                                                                    ssize_t* outlen,
                                                                    void* privData) noexcept {
  if (outbuf == nullptr || outlen == nullptr) {
    return ESP_ERR_INVALID_ARG;
  }
  *outbuf = nullptr;
  *outlen = 0;
  auto* self = static_cast<Esp32BleProvisioningPlatform*>(privData);
  if (self == nullptr || self->mutex_ == nullptr) {
    return ESP_FAIL;
  }
  if (xSemaphoreTake(self->mutex_, portMAX_DELAY) != pdTRUE) {
    return ESP_FAIL;
  }

  const std::string_view req =
      (inbuf != nullptr && inlen > 0)
          ? std::string_view(reinterpret_cast<const char*>(inbuf), static_cast<std::size_t>(inlen))
          : std::string_view{};
  std::size_t respLen = 0U;
  bool accepted = false;
  self->epScratchClaim_.clear();
  if (self->hooks_.onClaimContext != nullptr) {
    self->hooks_.onClaimContext(req, self->epScratchClaim_, accepted, self->epRespBuf_,
                                sizeof(self->epRespBuf_), respLen, self->hooks_.ctx);
  } else {
    writeStaticErrorJson("internal_error", self->epRespBuf_, sizeof(self->epRespBuf_), respLen);
  }

  if (accepted) {
    if (BlePlatformEvent* slot = self->reserveEventSlotLocked()) {
      slot->type = BlePlatformEventType::ClaimContextReceived;
      slot->claim = self->epScratchClaim_;
      self->commitEventSlotLocked();
    } else {
      writeStaticErrorJson("internal_error", self->epRespBuf_, sizeof(self->epRespBuf_), respLen);
    }
  }
  self->epScratchClaim_.clear();

  std::uint8_t* allocBuf = nullptr;
  if (respLen > 0U) {
    allocBuf = static_cast<std::uint8_t*>(std::malloc(respLen));
    if (allocBuf == nullptr) {
      secureZero(self->epRespBuf_, sizeof(self->epRespBuf_));
      xSemaphoreGive(self->mutex_);
      return ESP_ERR_NO_MEM;
    }
    std::memcpy(allocBuf, self->epRespBuf_, respLen);
  }
  secureZero(self->epRespBuf_, sizeof(self->epRespBuf_));
  xSemaphoreGive(self->mutex_);

  *outbuf = allocBuf;
  *outlen = static_cast<ssize_t>(respLen);
  return ESP_OK;
}

THINGSLINK_BLE_NOINLINE Error Esp32BleProvisioningPlatform::startBleProvisioning(
    const char* serviceName,
    const char* pop,
    const std::uint8_t uuid128[16],
    BleMemoryPolicy memoryPolicy,
    const BleEndpointHooks& hooks) noexcept {
  if (btMemoryReleased_) {
    return Error::Unsupported;
  }
  if (serviceName == nullptr || pop == nullptr || uuid128 == nullptr) {
    return Error::InvalidArgument;
  }
  if (!ensureMutex()) {
    return Error::TransportFailed;
  }

  // Never call nvs_flash_erase() on error; fail closed to protect NVS data.
  if (nvs_flash_init() != ESP_OK) {
    return Error::StorageFailed;
  }

  // Ensure Wi-Fi STA + default event loop are initialized, and disable Arduino's automatic
  // STA reconnect so it does not race with ESP-IDF network_prov_mgr failure state reset.
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);

  (void)memoryPolicy;
  unregisterProvEndHandler();
  while (xSemaphoreTake(deinitSem_, 0) == pdTRUE) {
  }
  if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    clearQueueLocked();
    hooks_ = hooks;
    endSignaled_ = false;
    sawDeinitCb_ = false;
    // ESP-IDF network_prov/wifi_prov scheme_ble copies service_uuid verbatim into BLE/NimBLE
    // 128-bit UUID storage (LSB-first). Convert public RFC 4122 big-endian UUID to BLE LSB-first.
    bleUuidBigEndianToLittleEndian(uuid128, uuidBuf_);
    xSemaphoreGive(mutex_);
  }

#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  // Register specific-ID END handler after WiFi.mode() so it runs strictly after Arduino
  // WiFiGeneric's ESP_EVENT_ANY_ID handler on sys_evt.
  if (esp_event_handler_instance_register(NETWORK_PROV_EVENT, NETWORK_PROV_END,
                                          &Esp32BleProvisioningPlatform::provEndEventHandler, this,
                                          &provEventHandle_) != ESP_OK) {
    return Error::TransportFailed;
  }

  network_prov_mgr_config_t cfg{};
  cfg.scheme = network_prov_scheme_ble;
  // Never auto-release BT memory inside scheme END handler; ThingsLinkBLEProvisioning invokes
  // releaseBtMemory() explicitly after stop+deinit ONLY when state == Provisioned.
  cfg.scheme_event_handler.event_cb = nullptr;
  cfg.scheme_event_handler.user_data = nullptr;
  cfg.app_event_handler.event_cb = &Esp32BleProvisioningPlatform::provAppEventCb;
  cfg.app_event_handler.user_data = this;

  if (network_prov_mgr_init(cfg) != ESP_OK) {
    unregisterProvEndHandler();
    return Error::TransportFailed;
  }
  if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    mgrInitialized_ = true;
    xSemaphoreGive(mutex_);
  }

  if (network_prov_mgr_endpoint_create(kBleEndpointDeviceInfo) != ESP_OK ||
      network_prov_mgr_endpoint_create(kBleEndpointClaimContext) != ESP_OK ||
      network_prov_scheme_ble_set_service_uuid(uuidBuf_) != ESP_OK ||
      network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_1,
                                          static_cast<const void*>(pop),
                                          serviceName,
                                          nullptr) != ESP_OK) {
    unregisterProvEndHandler();
    network_prov_mgr_deinit();
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
      mgrInitialized_ = false;
      active_ = false;
      xSemaphoreGive(mutex_);
    }
    return Error::TransportFailed;
  }
  if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    active_ = true;
    xSemaphoreGive(mutex_);
  }

  if (network_prov_mgr_endpoint_register(kBleEndpointDeviceInfo,
                                         &Esp32BleProvisioningPlatform::deviceInfoEndpointHandler,
                                         this) != ESP_OK ||
      network_prov_mgr_endpoint_register(kBleEndpointClaimContext,
                                         &Esp32BleProvisioningPlatform::claimContextEndpointHandler,
                                         this) != ESP_OK) {
    stopBleProvisioning();
    return Error::TransportFailed;
  }
#else
  if (esp_event_handler_instance_register(WIFI_PROV_EVENT, WIFI_PROV_END,
                                          &Esp32BleProvisioningPlatform::provEndEventHandler, this,
                                          &provEventHandle_) != ESP_OK) {
    return Error::TransportFailed;
  }

  wifi_prov_mgr_config_t cfg{};
  cfg.scheme = wifi_prov_scheme_ble;
  cfg.scheme_event_handler.event_cb = nullptr;
  cfg.scheme_event_handler.user_data = nullptr;
  cfg.app_event_handler.event_cb = &Esp32BleProvisioningPlatform::provAppEventCb;
  cfg.app_event_handler.user_data = this;

  if (wifi_prov_mgr_init(cfg) != ESP_OK) {
    unregisterProvEndHandler();
    return Error::TransportFailed;
  }
  if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    mgrInitialized_ = true;
    xSemaphoreGive(mutex_);
  }

  if (wifi_prov_mgr_endpoint_create(kBleEndpointDeviceInfo) != ESP_OK ||
      wifi_prov_mgr_endpoint_create(kBleEndpointClaimContext) != ESP_OK ||
      wifi_prov_scheme_ble_set_service_uuid(uuidBuf_) != ESP_OK ||
      wifi_prov_mgr_start_provisioning(WIFI_PROV_SECURITY_1,
                                       static_cast<const void*>(pop),
                                       serviceName,
                                       nullptr) != ESP_OK) {
    unregisterProvEndHandler();
    wifi_prov_mgr_deinit();
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
      mgrInitialized_ = false;
      active_ = false;
      xSemaphoreGive(mutex_);
    }
    return Error::TransportFailed;
  }
  if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    active_ = true;
    xSemaphoreGive(mutex_);
  }

  if (wifi_prov_mgr_endpoint_register(kBleEndpointDeviceInfo,
                                      &Esp32BleProvisioningPlatform::deviceInfoEndpointHandler,
                                      this) != ESP_OK ||
      wifi_prov_mgr_endpoint_register(kBleEndpointClaimContext,
                                      &Esp32BleProvisioningPlatform::claimContextEndpointHandler,
                                      this) != ESP_OK) {
    stopBleProvisioning();
    return Error::TransportFailed;
  }
#endif

  return Error::Ok;
}

void Esp32BleProvisioningPlatform::stopBleProvisioning() noexcept {
  bool needStop = false;
  bool alreadyEnding = false;
  if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    needStop = mgrInitialized_;
    alreadyEnding = endSignaled_;
    xSemaphoreGive(mutex_);
  } else {
    needStop = mgrInitialized_;
    alreadyEnding = endSignaled_;
  }

  if (needStop) {
    // Initiate stop via stop_provisioning() ONLY (never race with Arduino WiFiGeneric's
    // sys_evt NETWORK_PROV_END -> network_prov_mgr_deinit() call), then wait for sys_evt
    // provEndEventHandler() to signal deinitSem_ once deinit has fully completed.
    if (!alreadyEnding) {
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
      network_prov_mgr_stop_provisioning();
#else
      wifi_prov_mgr_stop_provisioning();
#endif
    }
    if (deinitSem_ != nullptr) {
      (void)xSemaphoreTake(deinitSem_, pdMS_TO_TICKS(5000U));
    }
  }

  unregisterProvEndHandler();

  bool stillInitialized = false;
  if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    stillInitialized = mgrInitialized_;
    xSemaphoreGive(mutex_);
  } else {
    stillInitialized = mgrInitialized_;
  }
  if (stillInitialized) {
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    network_prov_mgr_deinit();
#else
    wifi_prov_mgr_deinit();
#endif
  }

  if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    mgrInitialized_ = false;
    active_ = false;
    endSignaled_ = false;
    sawDeinitCb_ = false;
    clearQueueLocked();
    hooks_ = BleEndpointHooks{};
    xSemaphoreGive(mutex_);
  } else {
    mgrInitialized_ = false;
    active_ = false;
    endSignaled_ = false;
    sawDeinitCb_ = false;
  }
}

bool Esp32BleProvisioningPlatform::pollEvent(BlePlatformEvent& outEvent) noexcept {
  outEvent.clear();
  if (mutex_ == nullptr) {
    return false;
  }
  bool hasEvent = false;
  if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    if (queueCount_ > 0U) {
      outEvent = eventQueue_[queueHead_];
      eventQueue_[queueHead_].clear();
      queueHead_ = (queueHead_ + 1U) % kEventQueueSlots;
      --queueCount_;
      hasEvent = true;
    }
    xSemaphoreGive(mutex_);
  }
  return hasEvent;
}

Error Esp32BleProvisioningPlatform::resetWifiStateOnFailure() noexcept {
  if (!mgrInitialized_) {
    return Error::NotReady;
  }
  // Halt any pending STA association so esp_wifi_set_config(empty) inside IDF reset succeeds.
  WiFi.disconnect(false, false);
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  return (network_prov_mgr_reset_wifi_sm_state_on_failure() == ESP_OK) ? Error::Ok
                                                                       : Error::TransportFailed;
#else
  return (wifi_prov_mgr_reset_sm_state_on_failure() == ESP_OK) ? Error::Ok : Error::TransportFailed;
#endif
}

Error Esp32BleProvisioningPlatform::resetProvisionedWifi() noexcept {
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  return (network_prov_mgr_reset_wifi_provisioning() == ESP_OK) ? Error::Ok
                                                                : Error::StorageFailed;
#else
  return (wifi_prov_mgr_reset_provisioning() == ESP_OK) ? Error::Ok : Error::StorageFailed;
#endif
}

bool Esp32BleProvisioningPlatform::releaseBtMemory() noexcept {
  bool busy = false;
  if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    busy = active_ || mgrInitialized_;
    xSemaphoreGive(mutex_);
  } else {
    busy = active_ || mgrInitialized_;
  }
  if (busy) {
    return false;
  }
  if (btMemoryReleased_) {
    return true;
  }
#if defined(CONFIG_BT_CLASSIC_ENABLED)
  esp_err_t err = esp_bt_mem_release(ESP_BT_MODE_BTDM);
  if (err != ESP_OK) {
    // Classic BT memory may already have been released earlier on dual-mode chips (e.g., IDF 4.4);
    // fall back to releasing BLE memory directly.
    err = esp_bt_mem_release(ESP_BT_MODE_BLE);
  }
#else
  const esp_err_t err = esp_bt_mem_release(ESP_BT_MODE_BLE);
#endif
  if (err == ESP_OK) {
    btMemoryReleased_ = true;
    return true;
  }
  return false;
}

#else  // ESP32 chip without BLE hardware (e.g., ESP32-S2)

Error Esp32BleProvisioningPlatform::startBleProvisioning(const char*,
                                                         const char*,
                                                         const std::uint8_t[16],
                                                         BleMemoryPolicy,
                                                         const BleEndpointHooks&) noexcept {
  return Error::Unsupported;
}

void Esp32BleProvisioningPlatform::stopBleProvisioning() noexcept {}

bool Esp32BleProvisioningPlatform::pollEvent(BlePlatformEvent& outEvent) noexcept {
  outEvent.clear();
  return false;
}

Error Esp32BleProvisioningPlatform::resetWifiStateOnFailure() noexcept {
  return Error::Unsupported;
}

Error Esp32BleProvisioningPlatform::resetProvisionedWifi() noexcept {
  return Error::Unsupported;
}

bool Esp32BleProvisioningPlatform::releaseBtMemory() noexcept {
  return false;
}

#endif  // THINGSLINK_HAS_BLE_PROVISIONING
#endif  // defined(ARDUINO_ARCH_ESP32)

// --- ThingsLinkBLEProvisioning ---

void ThingsLinkBLEProvisioning::initDefaultMembers(const void* retainToken) noexcept {
  (void)retainToken;
  std::memcpy(serviceUuid_, kDefaultBleServiceUuid, sizeof(serviceUuid_));
#if defined(ARDUINO_ARCH_ESP32)
  platform_ = &ownedPlatform_;
  storage_ = &ownedStorage_;
#endif
}

void ThingsLinkBLEProvisioning::initCustomMembers(IBleProvisioningPlatform* platform,
                                                  IWiFiStorage* storage,
                                                  const void* retainToken) noexcept {
  (void)retainToken;
  platform_ = platform;
  storage_ = storage;
  std::memcpy(serviceUuid_, kDefaultBleServiceUuid, sizeof(serviceUuid_));
}

ThingsLinkBLEProvisioning::~ThingsLinkBLEProvisioning() noexcept {
  stop();
  if (holdsProvisioningLock_) {
    ThingsLinkProvisioningLock::release(ProvisioningTransport::Ble);
    holdsProvisioningLock_ = false;
  }
  pendingWifi_.clear();
  eventBuf_.clear();
  secureZero(activePop_, sizeof(activePop_));
}

Error ThingsLinkBLEProvisioning::setServiceUuid(const std::uint8_t uuid[16]) noexcept {
  if (active_) {
    lastError_ = Error::Busy;
    return lastError_;
  }
  if (!isValidBleServiceUuid(uuid)) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  std::memcpy(serviceUuid_, uuid, sizeof(serviceUuid_));
  lastError_ = Error::Ok;
  return Error::Ok;
}

void ThingsLinkBLEProvisioning::logDebug(LogLevel level, const char* msg) const noexcept {
  if (debugEnabled_ && platform_ != nullptr && msg != nullptr) {
    platform_->log(level, msg);
  }
}

void ThingsLinkBLEProvisioning::transitionState(BleProvisioningState next) noexcept {
  if (state_ == next) {
    return;
  }
  state_ = next;
  if (stateCb_ != nullptr) {
    stateCb_(state_, stateCtx_);
  }
}

void ThingsLinkBLEProvisioning::emitError(Error err, const char* detail) noexcept {
  lastError_ = err;
  if (errorCb_ != nullptr) {
    errorCb_(err, detail, errorCtx_);
  }
}

void ThingsLinkBLEProvisioning::snapshotPublicInfo() noexcept {
  std::memset(snapDeviceKey_, 0, sizeof(snapDeviceKey_));
  std::memset(snapProjectCode_, 0, sizeof(snapProjectCode_));
  std::memset(snapChipFamily_, 0, sizeof(snapChipFamily_));
  std::memset(snapProvMode_, 0, sizeof(snapProvMode_));

  if (mqttClient_ != nullptr) {
    copyBounded(snapDeviceKey_, sizeof(snapDeviceKey_), mqttClient_->getDeviceKey());
    copyBounded(snapProjectCode_, sizeof(snapProjectCode_), mqttClient_->getProjectCode());
  }
  const char* chip = (platform_ != nullptr) ? platform_->getChipFamily() : nullptr;
  copyBounded(snapChipFamily_, sizeof(snapChipFamily_),
              (chip != nullptr && chip[0] != '\0') ? std::string_view(chip)
                                                   : std::string_view("unknown"));
  copyBounded(snapProvMode_, sizeof(snapProvMode_), provisioningModeString(mqttClient_));
}

void ThingsLinkBLEProvisioning::onDeviceInfoEndpointThunk(std::string_view reqBody,
                                                          char* outJson,
                                                          std::size_t outCap,
                                                          std::size_t& outLen,
                                                          void* ctx) noexcept {
  auto* self = static_cast<ThingsLinkBLEProvisioning*>(ctx);
  if (self == nullptr) {
    writeStaticErrorJson("internal_error", outJson, outCap, outLen);
    return;
  }
  const BleDeviceInfoView view{
      std::string_view(self->snapDeviceKey_),
      std::string_view(self->instanceId_),
      std::string_view(self->snapChipFamily_),
      std::string_view(self->snapProvMode_),
  };
  (void)handleBleDeviceInfoRequest(reqBody, view, outJson, outCap, outLen);
}

void ThingsLinkBLEProvisioning::onClaimContextEndpointThunk(std::string_view reqBody,
                                                            BleClaimContext& outClaim,
                                                            bool& outAccepted,
                                                            char* outJson,
                                                            std::size_t outCap,
                                                            std::size_t& outLen,
                                                            void* ctx) noexcept {
  outAccepted = false;
  auto* self = static_cast<ThingsLinkBLEProvisioning*>(ctx);
  if (self == nullptr) {
    outClaim.clear();
    writeStaticErrorJson("internal_error", outJson, outCap, outLen);
    return;
  }
  outAccepted = handleBleClaimContextRequest(
      reqBody, std::string_view(self->snapProjectCode_), outClaim, outJson, outCap, outLen);
}

THINGSLINK_BLE_NOINLINE Error ThingsLinkBLEProvisioning::start(
    const BleProvisioningConfig& config) noexcept {
  if (platform_ == nullptr || !platform_->isSupported()) {
    lastError_ = Error::Unsupported;
    return lastError_;
  }
  if (btMemoryReleased_ || platform_->wasBtMemoryReleased()) {
    btMemoryReleased_ = true;
    lastError_ = Error::Unsupported;
    logDebug(LogLevel::Error, "ble-prov: BT memory already released, reboot required");
    return lastError_;
  }
  if (config.security != BleSecurityMode::Security1) {
    lastError_ = Error::Unsupported;
    logDebug(LogLevel::Error, "ble-prov: only protocomm Security 1 is supported");
    return lastError_;
  }
  if (config.pop == nullptr || !validateBlePop(std::string_view(config.pop))) {
    lastError_ = Error::InvalidCredentials;
    logDebug(LogLevel::Error, "ble-prov: invalid or weak PoP rejected");
    return lastError_;
  }
  if (!isValidBleServiceUuid(serviceUuid_)) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  if (active_) {
    lastError_ = Error::Busy;
    return lastError_;
  }

  std::memset(instanceId_, 0, sizeof(instanceId_));
  if (!platform_->getInstanceId(instanceId_, sizeof(instanceId_))) {
    lastError_ = Error::TransportFailed;
    return lastError_;
  }
  const std::string_view prefix =
      (config.serviceNamePrefix != nullptr) ? std::string_view(config.serviceNamePrefix)
                                            : std::string_view("TL");
  const Error nameErr =
      buildBleServiceName(prefix, std::string_view(instanceId_), serviceName_, sizeof(serviceName_));
  if (nameErr != Error::Ok) {
    lastError_ = nameErr;
    return lastError_;
  }

  if (!ThingsLinkProvisioningLock::tryAcquire(ProvisioningTransport::Ble)) {
    lastError_ = Error::Busy;
    logDebug(LogLevel::Warn, "ble-prov: provisioning lock busy (another transport active)");
    return lastError_;
  }
  holdsProvisioningLock_ = true;

  snapshotPublicInfo();
  pendingWifi_.clear();
  eventBuf_.clear();
  secureZero(activePop_, sizeof(activePop_));
  copyBounded(activePop_, sizeof(activePop_), std::string_view(config.pop));

  memoryPolicy_ = config.memoryPolicy;
  if (config.timeoutSec == 0U) {
    timeoutMs_ = 0ULL;
  } else {
    std::uint32_t clamped = config.timeoutSec;
    if (clamped < kMinBleTimeoutSec) clamped = kMinBleTimeoutSec;
    if (clamped > kMaxBleTimeoutSec) clamped = kMaxBleTimeoutSec;
    timeoutMs_ = static_cast<std::uint64_t>(clamped) * 1000ULL;
  }

  BleEndpointHooks hooks{};
  hooks.onDeviceInfo = &ThingsLinkBLEProvisioning::onDeviceInfoEndpointThunk;
  hooks.onClaimContext = &ThingsLinkBLEProvisioning::onClaimContextEndpointThunk;
  hooks.ctx = this;

  const Error startErr = platform_->startBleProvisioning(
      serviceName_, activePop_, serviceUuid_, memoryPolicy_, hooks);
  if (startErr != Error::Ok) {
    secureZero(activePop_, sizeof(activePop_));
    ThingsLinkProvisioningLock::release(ProvisioningTransport::Ble);
    holdsProvisioningLock_ = false;
    lastError_ = startErr;
    logDebug(LogLevel::Error, "ble-prov: platform failed to start BLE provisioning");
    return lastError_;
  }

  active_ = true;
  startedMs_ = platform_->monotonicMs();
  lastError_ = Error::Ok;
  logDebug(LogLevel::Info, "ble-prov: Security 1 BLE provisioning advertising started");
  transitionState(BleProvisioningState::Advertising);
  return Error::Ok;
}

void ThingsLinkBLEProvisioning::finishSessionCleanup(bool preserveProvisionedState) noexcept {
  if (platform_ != nullptr && active_) {
    platform_->stopBleProvisioning();
  }
  const bool shouldReleaseBt =
      preserveProvisionedState &&
      state_ == BleProvisioningState::Provisioned &&
      memoryPolicy_ == BleMemoryPolicy::ReleaseBtMemoryOnSuccess;
  if (platform_ != nullptr) {
    if (shouldReleaseBt && platform_->releaseBtMemory()) {
      btMemoryReleased_ = true;
    } else if (platform_->wasBtMemoryReleased()) {
      btMemoryReleased_ = true;
    }
  }
  active_ = false;
  pendingWifi_.clear();
  secureZero(activePop_, sizeof(activePop_));
  if (holdsProvisioningLock_) {
    ThingsLinkProvisioningLock::release(ProvisioningTransport::Ble);
    holdsProvisioningLock_ = false;
  }
  if (!preserveProvisionedState || state_ != BleProvisioningState::Provisioned) {
    transitionState(BleProvisioningState::Stopped);
  }
}

void ThingsLinkBLEProvisioning::stop() noexcept {
  if (!active_ && !holdsProvisioningLock_) {
    return;
  }
  const bool wasProvisioned = (state_ == BleProvisioningState::Provisioned);
  finishSessionCleanup(wasProvisioned);
  logDebug(LogLevel::Info, "ble-prov: BLE provisioning stopped");
}

Error ThingsLinkBLEProvisioning::resetProvisionedCredentials() noexcept {
  pendingWifi_.clear();
  Error err = Error::Ok;
  if (storage_ != nullptr) {
    err = ThingsLinkWifiStorage::clear(*storage_);
  }
  if (platform_ != nullptr && platform_->isSupported()) {
    const Error platErr = platform_->resetProvisionedWifi();
    if (err == Error::Ok && platErr != Error::Ok && platErr != Error::Unsupported) {
      err = platErr;
    }
  }
  lastError_ = err;
  logDebug(LogLevel::Info, "ble-prov: provisioned Wi-Fi credentials cleared");
  return err;
}

THINGSLINK_BLE_NOINLINE void ThingsLinkBLEProvisioning::handlePlatformEvent() noexcept {
  switch (eventBuf_.type) {
    case BlePlatformEventType::Started:
      if (state_ != BleProvisioningState::Provisioned) {
        transitionState(BleProvisioningState::Advertising);
      }
      break;

    case BlePlatformEventType::WifiCredRecv: {
      pendingWifi_.clear();
      const std::string_view ssid(eventBuf_.wifiCreds.ssid);
      const std::string_view pass(eventBuf_.wifiCreds.password);
      if (isValidWifiSsid(ssid) && isValidWifiPassword(pass)) {
        pendingWifi_ = eventBuf_.wifiCreds;
      } else {
        logDebug(LogLevel::Warn, "ble-prov: received malformed Wi-Fi credentials");
      }
      transitionState(BleProvisioningState::ConnectingWifi);
      logDebug(LogLevel::Info, "ble-prov: Wi-Fi credentials received, connecting STA");
      break;
    }

    case BlePlatformEventType::WifiCredSuccess: {
      char ssidCopy[kMaxWifiSsidBytes + 1]{};
      copyBounded(ssidCopy, sizeof(ssidCopy), std::string_view(pendingWifi_.ssid));

      if (storage_ != nullptr && pendingWifi_.ssid[0] != '\0') {
        const Error saveErr = ThingsLinkWifiStorage::save(*storage_, pendingWifi_);
        if (saveErr != Error::Ok) {
          pendingWifi_.clear();
          emitError(saveErr, "ble_wifi_storage_save_failed");
          logDebug(LogLevel::Error, "ble-prov: failed to persist TLWF credentials");
          transitionState(BleProvisioningState::Failed);
          break;
        }
        pendingWifi_.clear();
        logDebug(LogLevel::Info, "ble-prov: persisted TLWF Wi-Fi credentials with CRC32 read-back");
      } else {
        pendingWifi_.clear();
      }

      transitionState(BleProvisioningState::Provisioned);
      if (wifiProvCb_ != nullptr) {
        wifiProvCb_(std::string_view(ssidCopy), wifiProvCtx_);
      }
      break;
    }

    case BlePlatformEventType::WifiCredFail: {
      // Discard bad credentials without touching previously persisted TLWF storage.
      pendingWifi_.clear();
      transitionState(BleProvisioningState::Failed);
      emitError(Error::TransportFailed, "ble_wifi_connect_failed");
      logDebug(LogLevel::Warn, "ble-prov: STA connection failed, resetting prov state for retry");
      if (platform_ != nullptr) {
        (void)platform_->resetWifiStateOnFailure();
      }
      break;
    }

    case BlePlatformEventType::ClaimContextReceived: {
      logDebug(LogLevel::Info, "ble-prov: accepted tc-claim-context");
      if (claimCb_ != nullptr) {
        claimCb_(eventBuf_.claim, claimCtx_);
      }
      break;
    }

    case BlePlatformEventType::Ended: {
      if (eventBuf_.btMemoryReleased) {
        btMemoryReleased_ = true;
      }
      finishSessionCleanup(true);
      logDebug(LogLevel::Info, "ble-prov: provisioning service ended");
      break;
    }
  }
}

void ThingsLinkBLEProvisioning::process() noexcept {
  if (platform_ == nullptr) {
    return;
  }

  for (std::size_t i = 0; i < 8U; ++i) {
    if (!platform_->pollEvent(eventBuf_)) {
      break;
    }
    handlePlatformEvent();
    eventBuf_.clear();
  }

  if (active_ && timeoutMs_ > 0ULL && state_ != BleProvisioningState::Provisioned) {
    const std::uint64_t nowMs = platform_->monotonicMs();
    if (nowMs >= startedMs_ && (nowMs - startedMs_) >= timeoutMs_) {
      logDebug(LogLevel::Warn, "ble-prov: provisioning timed out, stopping BLE");
      emitError(Error::TransportFailed, "ble_provisioning_timeout");
      stop();
    }
  }
}

}  // namespace thingslink::esp
