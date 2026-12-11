#include "ThingsLinkWiFiManager.h"

#include "ThingsLinkProtocol.h"

#include <cstdio>
#include <cstring>
#include <limits>

#if defined(ARDUINO_ARCH_ESP32)
#include <Arduino.h>
#include <esp_idf_version.h>
#include <esp_timer.h>
#include <nvs.h>
#include <nvs_flash.h>
#if __has_include(<esp_mac.h>)
#include <esp_mac.h>
#else
#include <esp_system.h>
#endif
#elif defined(ARDUINO_ARCH_ESP8266)
#include <Arduino.h>
#include <FS.h>
#include <LittleFS.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define THINGSLINK_WIFI_NOINLINE __attribute__((noinline))
#else
#define THINGSLINK_WIFI_NOINLINE
#endif

namespace thingslink::esp {
namespace {

constexpr std::uint8_t kWifiMagic[4] = {'T', 'L', 'W', 'F'};
constexpr std::size_t kWifiHeaderOffset = 0;
constexpr std::size_t kWifiSsidOffset = 8;
constexpr std::size_t kWifiSsidSlotSize = kMaxWifiSsidBytes;           // 32
constexpr std::size_t kWifiPassOffset = kWifiSsidOffset + kWifiSsidSlotSize;  // 40
constexpr std::size_t kWifiPassSlotSize = kMaxWifiPasswordBytes;       // 64
constexpr std::size_t kWifiCrcOffset = kWifiPassOffset + kWifiPassSlotSize;   // 104

static_assert(kWifiCrcOffset + 4 == kWifiBlobBytes, "Wi-Fi BLOB layout mismatch");

#if defined(ARDUINO_ARCH_ESP8266)
const char kCaptivePortalHtml[] PROGMEM =
#else
constexpr char kCaptivePortalHtml[] =
#endif
    "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>ThingsLink Wi-Fi Setup</title><style>"
    "body{font-family:system-ui,-apple-system,sans-serif;max-width:440px;margin:20px auto;padding:0 16px;color:#111}"
    "h1{font-size:1.25rem;margin-bottom:8px}.card{border:1px solid #ddd;border-radius:8px;padding:12px;margin:12px 0}"
    "label{display:block;font-size:.9rem;margin:8px 0 4px}input{width:100%;box-sizing:border-box;padding:8px;border:1px solid #bbb;border-radius:6px}"
    "button{margin-top:10px;padding:8px 14px;border:0;border-radius:6px;background:#0b5fff;color:#fff;cursor:pointer}"
    "button.sec{background:#555}button.danger{background:#c62828}ul{list-style:none;padding:0;margin:8px 0}"
    "li{padding:6px 8px;border-bottom:1px solid #eee;cursor:pointer;display:flex;justify-content:space-between}"
    "li:hover{background:#f5f7ff}pre{font-size:.78rem;background:#f7f7f7;padding:8px;overflow:auto;border-radius:6px}"
    "</style></head><body><h1>ThingsLink Device Wi-Fi Setup</h1>"
    "<div class=\"card\"><button class=\"sec\" onclick=\"scan()\">Scan Wi-Fi</button>"
    "<ul id=\"nets\"></ul></div>"
    "<div class=\"card\"><label>SSID</label><input id=\"ssid\" maxlength=\"32\" autocomplete=\"off\">"
    "<label>Password</label><input id=\"pwd\" type=\"password\" maxlength=\"64\" autocomplete=\"off\">"
    "<button onclick=\"save()\">Save &amp; Connect</button>"
    "<button class=\"danger\" onclick=\"resetCfg()\">Reset Wi-Fi</button>"
    "<p id=\"st\"></p></div>"
    "<div class=\"card\"><button class=\"sec\" onclick=\"loadInfo()\">Device Info</button>"
    "<pre id=\"info\"></pre></div><script>"
    "async function scan(){const u=document.getElementById('nets');u.innerHTML='<li>Scanning...</li>';"
    "try{const r=await fetch('/api/wifilist');const a=await r.json();u.innerHTML='';"
    "a.forEach(n=>{const li=document.createElement('li');li.textContent=n.ssid+' ('+n.quality+'%, '+n.auth+')';"
    "li.onclick=()=>{document.getElementById('ssid').value=n.ssid;};u.appendChild(li);});"
    "if(!a.length)u.innerHTML='<li>No networks found</li>';}catch(e){u.innerHTML='<li>Scan failed</li>';}}"
    "async function save(){const st=document.getElementById('st');st.textContent='Saving...';"
    "const body=JSON.stringify({ssid:document.getElementById('ssid').value,password:document.getElementById('pwd').value,connect:true});"
    "try{const r=await fetch('/api/wifisave',{method:'POST',headers:{'Content-Type':'application/json'},body});"
    "const j=await r.json();st.textContent=j.ok?('Status: '+j.status):('Error: '+(j.error||'failed'));"
    "if(j.ok)setTimeout(pollStatus,1200);}catch(e){st.textContent='Request failed';}}"
    "async function pollStatus(){try{const r=await fetch('/api/wifistatus');const j=await r.json();"
    "document.getElementById('st').textContent='Status: '+j.status+(j.local_ip?' ('+j.local_ip+')':'');"
    "if(j.status==='connecting')setTimeout(pollStatus,1500);}catch(e){}}"
    "async function resetCfg(){try{await fetch('/api/reset',{method:'POST'});"
    "document.getElementById('st').textContent='Wi-Fi settings cleared';}catch(e){}}"
    "async function loadInfo(){try{const r=await fetch('/api/info');const j=await r.json();"
    "document.getElementById('info').textContent=JSON.stringify(j,null,2);}catch(e){}}"
    "scan();</script></body></html>";

std::uint32_t crc32UpdateByte(std::uint32_t crc, std::uint8_t byte) noexcept {
  crc ^= static_cast<std::uint32_t>(byte);
  for (int bit = 0; bit < 8; ++bit) {
    if ((crc & 1U) != 0U) {
      crc = (crc >> 1) ^ 0xEDB88320U;
    } else {
      crc >>= 1;
    }
  }
  return crc;
}

std::uint32_t crc32Update(std::uint32_t crc, const std::uint8_t* data, std::size_t len) noexcept {
  for (std::size_t i = 0; i < len; ++i) {
    crc = crc32UpdateByte(crc, data[i]);
  }
  return crc;
}

std::uint32_t crc32UpdateZeros(std::uint32_t crc, std::size_t count) noexcept {
  for (std::size_t i = 0; i < count; ++i) {
    crc = crc32UpdateByte(crc, 0U);
  }
  return crc;
}

void writeU32Le(std::uint8_t* out, std::uint32_t value) noexcept {
  out[0] = static_cast<std::uint8_t>(value & 0xFFU);
  out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
  out[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
  out[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

std::uint32_t readU32Le(const std::uint8_t* in) noexcept {
  return static_cast<std::uint32_t>(in[0]) |
         (static_cast<std::uint32_t>(in[1]) << 8) |
         (static_cast<std::uint32_t>(in[2]) << 16) |
         (static_cast<std::uint32_t>(in[3]) << 24);
}

std::size_t boundedStrLen(const char* buf, std::size_t cap) noexcept {
  std::size_t len = 0;
  while (len < cap && buf[len] != '\0') {
    ++len;
  }
  return len;
}

bool hasControlOrNul(std::string_view sv) noexcept {
  for (char ch : sv) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20U || c == 0x7FU) {
      return true;
    }
  }
  return false;
}

void copyBoundedString(char* dst, std::size_t dstCap, std::string_view src) noexcept {
  if (dst == nullptr || dstCap == 0U) {
    return;
  }
  const std::size_t n = (src.size() < dstCap - 1U) ? src.size() : (dstCap - 1U);
  if (n > 0U) {
    std::memcpy(dst, src.data(), n);
  }
  dst[n] = '\0';
}

bool verifyZeroPaddedSlot(const std::uint8_t* actual,
                          const char* expected,
                          std::size_t expectedLen,
                          std::size_t slotSize,
                          std::uint32_t& runningCrc) noexcept {
  if (expectedLen > slotSize) {
    return false;
  }
  if (expectedLen > 0U && std::memcmp(actual, expected, expectedLen) != 0) {
    return false;
  }
  for (std::size_t i = expectedLen; i < slotSize; ++i) {
    if (actual[i] != 0U) {
      return false;
    }
  }
  if (expectedLen > 0U) {
    runningCrc = crc32Update(runningCrc, reinterpret_cast<const std::uint8_t*>(expected), expectedLen);
  }
  runningCrc = crc32UpdateZeros(runningCrc, slotSize - expectedLen);
  return true;
}

THINGSLINK_WIFI_NOINLINE Error encodeAndWriteWifiBlob(IWiFiStorage& storage,
                                                      const StoredWifiCredentials& creds) noexcept {
  std::uint8_t writeBuf[kWifiBlobBytes]{};
  std::size_t encodedLen = 0;
  const Error encErr = encodeWifiBlob(creds, writeBuf, sizeof(writeBuf), encodedLen);
  if (encErr != Error::Ok || encodedLen != kWifiBlobBytes) {
    secureZero(writeBuf, sizeof(writeBuf));
    return Error::StorageFailed;
  }
  const Error saveErr = storage.saveBlob(writeBuf, encodedLen);
  secureZero(writeBuf, sizeof(writeBuf));
  return (saveErr == Error::Ok) ? Error::Ok : Error::StorageFailed;
}

THINGSLINK_WIFI_NOINLINE Error readBackAndVerifyWifiBlob(
    IWiFiStorage& storage,
    const StoredWifiCredentials& creds) noexcept {
  const std::size_t ssidLen = boundedStrLen(creds.ssid, sizeof(creds.ssid));
  const std::size_t passLen = boundedStrLen(creds.password, sizeof(creds.password));
  if (ssidLen >= sizeof(creds.ssid) || passLen >= sizeof(creds.password) ||
      !isValidWifiSsid(std::string_view(creds.ssid, ssidLen)) ||
      !isValidWifiPassword(std::string_view(creds.password, passLen))) {
    return Error::StorageFailed;
  }

  std::uint8_t readBuf[kWifiBlobBytes]{};
  std::size_t readLen = 0;
  const StorageReadStatus status = storage.loadBlob(readBuf, sizeof(readBuf), readLen);
  if (status != StorageReadStatus::Found || readLen != kWifiBlobBytes) {
    secureZero(readBuf, sizeof(readBuf));
    return Error::StorageFailed;
  }

  std::uint8_t expectedHeader[8]{};
  expectedHeader[0] = kWifiMagic[0];
  expectedHeader[1] = kWifiMagic[1];
  expectedHeader[2] = kWifiMagic[2];
  expectedHeader[3] = kWifiMagic[3];
  expectedHeader[4] = kWifiBlobVersion;
  expectedHeader[5] = 0U;
  expectedHeader[6] = static_cast<std::uint8_t>(ssidLen);
  expectedHeader[7] = static_cast<std::uint8_t>(passLen);

  bool match = (std::memcmp(readBuf + kWifiHeaderOffset, expectedHeader, sizeof(expectedHeader)) == 0);
  std::uint32_t crc = crc32Update(0xFFFFFFFFU, expectedHeader, sizeof(expectedHeader));

  if (match) {
    match = verifyZeroPaddedSlot(readBuf + kWifiSsidOffset, creds.ssid, ssidLen,
                                 kWifiSsidSlotSize, crc);
  }
  if (match) {
    match = verifyZeroPaddedSlot(readBuf + kWifiPassOffset, creds.password, passLen,
                                 kWifiPassSlotSize, crc);
  }
  if (match) {
    std::uint8_t expectedCrc[4]{};
    writeU32Le(expectedCrc, crc ^ 0xFFFFFFFFU);
    match = (std::memcmp(readBuf + kWifiCrcOffset, expectedCrc, sizeof(expectedCrc)) == 0);
  }

  secureZero(readBuf, sizeof(readBuf));
  return match ? Error::Ok : Error::StorageFailed;
}

// --- Minimal zero-heap JSON response writer ---

struct JsonBufWriter {
  char* buf{nullptr};
  std::size_t cap{0};
  std::size_t len{0};
  bool failed{false};

  JsonBufWriter(char* b, std::size_t c) noexcept : buf(b), cap(c) {}

  void appendRaw(std::string_view sv) noexcept {
    if (failed) {
      return;
    }
    if (sv.size() > cap - len) {
      failed = true;
      return;
    }
    if (!sv.empty()) {
      std::memcpy(buf + len, sv.data(), sv.size());
      len += sv.size();
    }
  }

  void appendChar(char c) noexcept {
    if (failed || len >= cap) {
      failed = true;
      return;
    }
    buf[len++] = c;
  }

  void appendEscaped(std::string_view sv) noexcept {
    if (failed) {
      return;
    }
    std::size_t written = 0;
    const Error err = escapeJsonString(sv, buf + len, cap - len + 1U, &written);
    if (err != Error::Ok) {
      failed = true;
      return;
    }
    len += written;
  }

  void appendBool(bool v) noexcept {
    appendRaw(v ? "true" : "false");
  }

  void appendU64(std::uint64_t v) noexcept {
    char tmp[24]{};
    const int n = std::snprintf(tmp, sizeof(tmp), "%llu", static_cast<unsigned long long>(v));
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(tmp)) {
      failed = true;
      return;
    }
    appendRaw(std::string_view(tmp, static_cast<std::size_t>(n)));
  }

  void appendI64(std::int64_t v) noexcept {
    char tmp[24]{};
    const int n = std::snprintf(tmp, sizeof(tmp), "%lld", static_cast<long long>(v));
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(tmp)) {
      failed = true;
      return;
    }
    appendRaw(std::string_view(tmp, static_cast<std::size_t>(n)));
  }

  void appendFieldStr(std::string_view key, std::string_view val, bool first = false) noexcept {
    if (!first) {
      appendChar(',');
    }
    appendChar('"');
    appendRaw(key);
    appendRaw("\":");
    appendEscaped(val);
  }

  void appendFieldBool(std::string_view key, bool val, bool first = false) noexcept {
    if (!first) {
      appendChar(',');
    }
    appendChar('"');
    appendRaw(key);
    appendRaw("\":");
    appendBool(val);
  }

  void appendFieldU64(std::string_view key, std::uint64_t val, bool first = false) noexcept {
    if (!first) {
      appendChar(',');
    }
    appendChar('"');
    appendRaw(key);
    appendRaw("\":");
    appendU64(val);
  }

  void appendFieldI64(std::string_view key, std::int64_t val, bool first = false) noexcept {
    if (!first) {
      appendChar(',');
    }
    appendChar('"');
    appendRaw(key);
    appendRaw("\":");
    appendI64(val);
  }

  void finalize() noexcept {
    if (buf != nullptr && len <= cap) {
      buf[len] = '\0';
    }
  }
};

// --- Minimal zero-heap validated JSON scanner for POST /api/wifisave ---

inline bool isJsonWs(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

inline void skipJsonWs(std::string_view sv, std::size_t& pos) noexcept {
  while (pos < sv.size() && isJsonWs(sv[pos])) {
    ++pos;
  }
}

inline int hexVal(char c) noexcept {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return 10 + (c - 'a');
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + (c - 'A');
  }
  return -1;
}

bool parseHex4(std::string_view sv, std::size_t pos, std::uint32_t& out) noexcept {
  if (pos + 4U > sv.size()) {
    return false;
  }
  std::uint32_t v = 0;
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

bool appendUtf8CodePoint(std::uint32_t cp, char* out, std::size_t outCap, std::size_t& pos) noexcept {
  if (cp <= 0x7FU) {
    if (pos + 1U >= outCap) {
      return false;
    }
    out[pos++] = static_cast<char>(cp);
    return true;
  }
  if (cp <= 0x7FFU) {
    if (pos + 2U >= outCap) {
      return false;
    }
    out[pos++] = static_cast<char>(0xC0U | (cp >> 6));
    out[pos++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  if (cp <= 0xFFFFU) {
    if (pos + 3U >= outCap) {
      return false;
    }
    out[pos++] = static_cast<char>(0xE0U | (cp >> 12));
    out[pos++] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
    out[pos++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  if (cp <= 0x10FFFFU) {
    if (pos + 4U >= outCap) {
      return false;
    }
    out[pos++] = static_cast<char>(0xF0U | (cp >> 18));
    out[pos++] = static_cast<char>(0x80U | ((cp >> 12) & 0x3FU));
    out[pos++] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
    out[pos++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  return false;
}

bool decodeValidatedJsonString(std::string_view token,
                               char* out,
                               std::size_t outCap,
                               std::size_t& outLen) noexcept {
  outLen = 0;
  if (out == nullptr || outCap == 0U) {
    return false;
  }
  out[0] = '\0';
  if (token.size() < 2U || token.front() != '"' || token.back() != '"') {
    return false;
  }
  std::size_t i = 1U;
  const std::size_t end = token.size() - 1U;
  std::size_t w = 0U;
  while (i < end) {
    const char c = token[i++];
    if (c != '\\') {
      if (w + 1U >= outCap) {
        secureZero(out, outCap);
        return false;
      }
      out[w++] = c;
      continue;
    }
    if (i >= end) {
      secureZero(out, outCap);
      return false;
    }
    const char esc = token[i++];
    switch (esc) {
      case '"':
      case '\\':
      case '/':
        if (w + 1U >= outCap) {
          secureZero(out, outCap);
          return false;
        }
        out[w++] = esc;
        break;
      case 'b':
        if (w + 1U >= outCap) {
          secureZero(out, outCap);
          return false;
        }
        out[w++] = '\b';
        break;
      case 'f':
        if (w + 1U >= outCap) {
          secureZero(out, outCap);
          return false;
        }
        out[w++] = '\f';
        break;
      case 'n':
        if (w + 1U >= outCap) {
          secureZero(out, outCap);
          return false;
        }
        out[w++] = '\n';
        break;
      case 'r':
        if (w + 1U >= outCap) {
          secureZero(out, outCap);
          return false;
        }
        out[w++] = '\r';
        break;
      case 't':
        if (w + 1U >= outCap) {
          secureZero(out, outCap);
          return false;
        }
        out[w++] = '\t';
        break;
      case 'u': {
        std::uint32_t u1 = 0;
        if (!parseHex4(token, i, u1)) {
          secureZero(out, outCap);
          return false;
        }
        i += 4U;
        std::uint32_t cp = u1;
        if (u1 >= 0xD800U && u1 <= 0xDBFFU) {
          std::uint32_t u2 = 0;
          if (i + 6U > end || token[i] != '\\' || token[i + 1U] != 'u' ||
              !parseHex4(token, i + 2U, u2)) {
            secureZero(out, outCap);
            return false;
          }
          i += 6U;
          cp = 0x10000U + (((u1 - 0xD800U) << 10) | (u2 - 0xDC00U));
        }
        if (!appendUtf8CodePoint(cp, out, outCap, w)) {
          secureZero(out, outCap);
          return false;
        }
        break;
      }
      default:
        secureZero(out, outCap);
        return false;
    }
  }
  out[w] = '\0';
  outLen = w;
  return true;
}

bool skipValidatedString(std::string_view sv, std::size_t& pos) noexcept {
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

bool skipValidatedValue(std::string_view sv, std::size_t& pos) noexcept {
  skipJsonWs(sv, pos);
  if (pos >= sv.size()) {
    return false;
  }
  const char c = sv[pos];
  if (c == '"') {
    return skipValidatedString(sv, pos);
  }
  if (c == '{' || c == '[') {
    std::size_t depth = 0;
    while (pos < sv.size()) {
      const char ch = sv[pos];
      if (ch == '"') {
        if (!skipValidatedString(sv, pos)) {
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
  while (pos < sv.size()) {
    const char ch = sv[pos];
    if (ch == ',' || ch == '}' || ch == ']' || isJsonWs(ch)) {
      break;
    }
    ++pos;
  }
  return true;
}

void setJsonErrorResponse(PortalHttpResponse& resp, int status, const char* code) noexcept {
  resp.clear();
  resp.statusCode = status;
  resp.contentType = "application/json; charset=utf-8";
  resp.noStore = true;
  JsonBufWriter w(resp.body, kMaxPortalResponseBodyBytes);
  w.appendRaw("{\"ok\":false,\"error\":");
  w.appendEscaped(code != nullptr ? std::string_view(code) : std::string_view("error"));
  w.appendChar('}');
  w.finalize();
  resp.bodyLen = w.len;
}

bool isCaptiveProbePath(std::string_view path) noexcept {
  return path == "/generate_204" || path == "/gen_204" ||
         path == "/hotspot-detect.html" || path == "/library/test/success.html" ||
         path == "/ncsi.txt" || path == "/connecttest.txt" ||
         path == "/fwlink" || path == "/redirect";
}

#if defined(ARDUINO_ARCH_ESP32)

const char* esp32AuthModeName(wifi_auth_mode_t mode) noexcept {
  switch (mode) {
    case WIFI_AUTH_OPEN:
      return "OPEN";
    case WIFI_AUTH_WEP:
      return "WEP";
    case WIFI_AUTH_WPA_PSK:
      return "WPA";
    case WIFI_AUTH_WPA2_PSK:
      return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:
      return "WPA_WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE:
      return "WPA2_ENT";
    case WIFI_AUTH_WPA3_PSK:
      return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:
      return "WPA2_WPA3";
    default:
      return "UNKNOWN";
  }
}

#elif defined(ARDUINO_ARCH_ESP8266)

const char* esp8266AuthModeName(std::uint8_t encType) noexcept {
  switch (encType) {
    case ENC_TYPE_NONE:
      return "OPEN";
    case ENC_TYPE_WEP:
      return "WEP";
    case ENC_TYPE_TKIP:
      return "WPA";
    case ENC_TYPE_CCMP:
      return "WPA2";
    case ENC_TYPE_AUTO:
      return "WPA_WPA2";
    default:
      return "UNKNOWN";
  }
}

#endif

}  // namespace

// --- Pure C++17 Wi-Fi validators, quality helper, and BLOB codec ---

bool isValidWifiSsid(std::string_view ssid) noexcept {
  if (ssid.empty() || ssid.size() > kMaxWifiSsidBytes) {
    return false;
  }
  if (hasControlOrNul(ssid)) {
    return false;
  }
  return isValidUtf8(ssid);
}

bool isValidWifiPassword(std::string_view password) noexcept {
  if (password.size() > kMaxWifiPasswordBytes) {
    return false;
  }
  if (hasControlOrNul(password)) {
    return false;
  }
  return isValidUtf8(password);
}

int rssiToSignalQuality(int rssi) noexcept {
  if (rssi <= -100) {
    return 0;
  }
  if (rssi >= -50) {
    return 100;
  }
  return 2 * (rssi + 100);
}

Error encodeWifiBlob(const StoredWifiCredentials& creds,
                     std::uint8_t* outBuf,
                     std::size_t outCap,
                     std::size_t& outLen) noexcept {
  outLen = 0;
  if (outBuf == nullptr || outCap < kWifiBlobBytes) {
    return Error::BufferTooSmall;
  }
  const std::size_t ssidLen = boundedStrLen(creds.ssid, sizeof(creds.ssid));
  const std::size_t passLen = boundedStrLen(creds.password, sizeof(creds.password));
  if (ssidLen >= sizeof(creds.ssid) || passLen >= sizeof(creds.password) ||
      !isValidWifiSsid(std::string_view(creds.ssid, ssidLen)) ||
      !isValidWifiPassword(std::string_view(creds.password, passLen))) {
    return Error::InvalidCredentials;
  }

  std::memset(outBuf, 0, kWifiBlobBytes);
  outBuf[0] = kWifiMagic[0];
  outBuf[1] = kWifiMagic[1];
  outBuf[2] = kWifiMagic[2];
  outBuf[3] = kWifiMagic[3];
  outBuf[4] = kWifiBlobVersion;
  outBuf[5] = 0U;
  outBuf[6] = static_cast<std::uint8_t>(ssidLen);
  outBuf[7] = static_cast<std::uint8_t>(passLen);

  std::memcpy(outBuf + kWifiSsidOffset, creds.ssid, ssidLen);
  if (passLen > 0U) {
    std::memcpy(outBuf + kWifiPassOffset, creds.password, passLen);
  }

  const std::uint32_t crc = crc32Update(0xFFFFFFFFU, outBuf, kWifiCrcOffset) ^ 0xFFFFFFFFU;
  writeU32Le(outBuf + kWifiCrcOffset, crc);
  outLen = kWifiBlobBytes;
  return Error::Ok;
}

Error decodeWifiBlob(const std::uint8_t* data,
                     std::size_t len,
                     StoredWifiCredentials& outCreds) noexcept {
  outCreds.clear();
  auto fail = [&](Error err) noexcept -> Error {
    outCreds.clear();
    return err;
  };

  if (data == nullptr || len != kWifiBlobBytes) {
    return fail(Error::InvalidMessage);
  }
  if (std::memcmp(data, kWifiMagic, sizeof(kWifiMagic)) != 0) {
    return fail(Error::InvalidMessage);
  }
  if (data[4] != kWifiBlobVersion || data[5] != 0U) {
    return fail(Error::InvalidVersion);
  }

  const std::uint32_t computedCrc = crc32Update(0xFFFFFFFFU, data, kWifiCrcOffset) ^ 0xFFFFFFFFU;
  const std::uint32_t storedCrc = readU32Le(data + kWifiCrcOffset);
  if (computedCrc != storedCrc) {
    return fail(Error::InvalidMessage);
  }

  const std::size_t ssidLen = data[6];
  const std::size_t passLen = data[7];
  if (ssidLen == 0U || ssidLen > kWifiSsidSlotSize || passLen > kWifiPassSlotSize) {
    return fail(Error::InvalidCredentials);
  }

  auto checkSlot = [](const std::uint8_t* slot, std::size_t usedLen,
                      std::size_t slotSize) noexcept -> bool {
    for (std::size_t i = 0; i < usedLen; ++i) {
      if (slot[i] == 0U) {
        return false;
      }
    }
    for (std::size_t i = usedLen; i < slotSize; ++i) {
      if (slot[i] != 0U) {
        return false;
      }
    }
    return true;
  };

  if (!checkSlot(data + kWifiSsidOffset, ssidLen, kWifiSsidSlotSize) ||
      !checkSlot(data + kWifiPassOffset, passLen, kWifiPassSlotSize)) {
    return fail(Error::InvalidCredentials);
  }

  std::memcpy(outCreds.ssid, data + kWifiSsidOffset, ssidLen);
  outCreds.ssid[ssidLen] = '\0';
  if (passLen > 0U) {
    std::memcpy(outCreds.password, data + kWifiPassOffset, passLen);
  }
  outCreds.password[passLen] = '\0';

  if (!isValidWifiSsid(std::string_view(outCreds.ssid, ssidLen)) ||
      !isValidWifiPassword(std::string_view(outCreds.password, passLen))) {
    return fail(Error::InvalidCredentials);
  }
  return Error::Ok;
}

// --- ThingsLinkWifiStorage ---

Error ThingsLinkWifiStorage::save(IWiFiStorage& storage,
                                  const StoredWifiCredentials& creds) noexcept {
  if (encodeAndWriteWifiBlob(storage, creds) != Error::Ok) {
    return Error::StorageFailed;
  }
  return readBackAndVerifyWifiBlob(storage, creds);
}

StorageReadStatus ThingsLinkWifiStorage::load(IWiFiStorage& storage,
                                              StoredWifiCredentials& outCreds) noexcept {
  outCreds.clear();
  std::uint8_t readBuf[kWifiBlobBytes]{};
  std::size_t readLen = 0;
  const StorageReadStatus status = storage.loadBlob(readBuf, sizeof(readBuf), readLen);
  if (status != StorageReadStatus::Found) {
    secureZero(readBuf, sizeof(readBuf));
    return status;
  }
  const Error decErr = decodeWifiBlob(readBuf, readLen, outCreds);
  secureZero(readBuf, sizeof(readBuf));
  if (decErr != Error::Ok) {
    outCreds.clear();
    return StorageReadStatus::Error;
  }
  return StorageReadStatus::Found;
}

Error ThingsLinkWifiStorage::clear(IWiFiStorage& storage) noexcept {
  if (storage.clearBlob() != Error::Ok) {
    return Error::StorageFailed;
  }
  std::uint8_t probeBuf[kWifiBlobBytes]{};
  std::size_t probeLen = 0;
  const StorageReadStatus status = storage.loadBlob(probeBuf, sizeof(probeBuf), probeLen);
  secureZero(probeBuf, sizeof(probeBuf));
  return (status == StorageReadStatus::NotFound) ? Error::Ok : Error::StorageFailed;
}

// --- Pure C++17 Portal HTTP/1.1 & Captive Portal DNS Wire Helpers ---

namespace {

bool asciiEqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    unsigned char ca = static_cast<unsigned char>(a[i]);
    unsigned char cb = static_cast<unsigned char>(b[i]);
    if (ca >= 'A' && ca <= 'Z') {
      ca = static_cast<unsigned char>(ca + ('a' - 'A'));
    }
    if (cb >= 'A' && cb <= 'Z') {
      cb = static_cast<unsigned char>(cb + ('a' - 'A'));
    }
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

std::string_view trimHttpLws(std::string_view sv) noexcept {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
    sv.remove_suffix(1);
  }
  return sv;
}

#if defined(ARDUINO_ARCH_ESP32)
const char* httpReasonPhrase(int code) noexcept {
  switch (code) {
    case 200:
      return "OK";
    case 302:
      return "Found";
    case 400:
      return "Bad Request";
    case 404:
      return "Not Found";
    case 405:
      return "Method Not Allowed";
    case 413:
      return "Payload Too Large";
    case 414:
      return "URI Too Long";
    case 431:
      return "Request Header Fields Too Large";
    case 500:
      return "Internal Server Error";
    case 503:
      return "Service Unavailable";
    default:
      return "OK";
  }
}
#endif

}  // namespace

PortalHttpParseStatus parsePortalHttpHead(std::string_view raw,
                                          std::size_t maxPathBytes,
                                          ParsedPortalHttpHead& out) noexcept {
  out = ParsedPortalHttpHead{};
  const std::size_t headEnd = raw.find("\r\n\r\n");
  if (headEnd == std::string_view::npos) {
    return PortalHttpParseStatus::Incomplete;
  }

  const std::size_t lineEnd = raw.find("\r\n");
  if (lineEnd == std::string_view::npos || lineEnd > headEnd) {
    return PortalHttpParseStatus::BadRequest;
  }

  const std::string_view reqLine = raw.substr(0, lineEnd);
  const std::size_t sp1 = reqLine.find(' ');
  if (sp1 == std::string_view::npos || sp1 == 0U) {
    return PortalHttpParseStatus::BadRequest;
  }
  const std::string_view methodTok = reqLine.substr(0, sp1);
  const std::size_t sp2 = reqLine.find(' ', sp1 + 1U);
  if (sp2 == std::string_view::npos || sp2 <= sp1 + 1U) {
    return PortalHttpParseStatus::BadRequest;
  }
  const std::string_view targetTok = reqLine.substr(sp1 + 1U, sp2 - (sp1 + 1U));
  const std::string_view versionTok = reqLine.substr(sp2 + 1U);
  if (versionTok.size() != 8U || versionTok.substr(0, 7) != "HTTP/1." ||
      (versionTok[7] != '0' && versionTok[7] != '1')) {
    return PortalHttpParseStatus::BadRequest;
  }

  if (methodTok == "GET") {
    out.method = PortalHttpMethod::Get;
  } else if (methodTok == "POST") {
    out.method = PortalHttpMethod::Post;
  } else {
    out.method = PortalHttpMethod::Other;
  }

  const std::size_t queryPos = targetTok.find('?');
  const std::string_view pathTok =
      (queryPos == std::string_view::npos) ? targetTok : targetTok.substr(0, queryPos);
  if (pathTok.empty() || pathTok.front() != '/') {
    return PortalHttpParseStatus::BadRequest;
  }
  if (pathTok.size() > maxPathBytes) {
    return PortalHttpParseStatus::UriTooLong;
  }

  out.pathOffset = sp1 + 1U;
  out.pathLen = pathTok.size();
  out.headerEndOffset = headEnd + 4U;

  std::size_t cursor = lineEnd + 2U;
  while (cursor < headEnd) {
    const std::size_t nextCrLf = raw.find("\r\n", cursor);
    if (nextCrLf == std::string_view::npos || nextCrLf > headEnd) {
      return PortalHttpParseStatus::BadRequest;
    }
    const std::string_view hdrLine = raw.substr(cursor, nextCrLf - cursor);
    cursor = nextCrLf + 2U;

    const std::size_t colon = hdrLine.find(':');
    if (colon == std::string_view::npos || colon == 0U) {
      return PortalHttpParseStatus::BadRequest;
    }
    const std::string_view name = trimHttpLws(hdrLine.substr(0, colon));
    const std::string_view val = trimHttpLws(hdrLine.substr(colon + 1U));

    if (asciiEqualsIgnoreCase(name, "content-length")) {
      if (val.empty()) {
        return PortalHttpParseStatus::BadRequest;
      }
      std::size_t parsedLen = 0U;
      constexpr std::size_t kCapLen = 1048576U;
      for (char ch : val) {
        if (ch < '0' || ch > '9') {
          return PortalHttpParseStatus::BadRequest;
        }
        if (parsedLen <= kCapLen) {
          parsedLen = parsedLen * 10U + static_cast<std::size_t>(ch - '0');
          if (parsedLen > kCapLen) {
            parsedLen = kCapLen + 1U;
          }
        }
      }
      if (out.hasContentLength && out.contentLength != parsedLen) {
        return PortalHttpParseStatus::BadRequest;
      }
      out.hasContentLength = true;
      out.contentLength = parsedLen;
    } else if (asciiEqualsIgnoreCase(name, "transfer-encoding")) {
      if (out.method == PortalHttpMethod::Post) {
        return PortalHttpParseStatus::BadRequest;
      }
    }
  }

  return PortalHttpParseStatus::Ok;
}

std::size_t buildCaptiveDnsReply(const std::uint8_t* query,
                                 std::size_t queryLen,
                                 const std::uint8_t softApIp[4],
                                 std::uint8_t* outBuf,
                                 std::size_t outCap) noexcept {
  if (query == nullptr || softApIp == nullptr || outBuf == nullptr ||
      queryLen < 12U || queryLen > 512U || outCap < queryLen) {
    return 0U;
  }
  // Accept standard queries only (QR == 0, OPCODE == 0) with QDCOUNT >= 1.
  if ((query[2] & 0xF8U) != 0U) {
    return 0U;
  }
  const std::uint16_t qdCount =
      static_cast<std::uint16_t>((static_cast<std::uint16_t>(query[4]) << 8U) | query[5]);
  if (qdCount == 0U) {
    return 0U;
  }

  std::size_t pos = 12U;
  bool foundTerminator = false;
  while (pos < queryLen) {
    const std::uint8_t labelLen = query[pos];
    if (labelLen == 0U) {
      ++pos;
      foundTerminator = true;
      break;
    }
    if ((labelLen & 0xC0U) != 0U || labelLen > 63U || (pos + 1U + labelLen) > queryLen) {
      return 0U;
    }
    pos += 1U + static_cast<std::size_t>(labelLen);
  }
  if (!foundTerminator || (pos + 4U) > queryLen) {
    return 0U;
  }

  const std::uint16_t qType =
      static_cast<std::uint16_t>((static_cast<std::uint16_t>(query[pos]) << 8U) | query[pos + 1U]);
  const std::uint16_t qClass =
      static_cast<std::uint16_t>((static_cast<std::uint16_t>(query[pos + 2U]) << 8U) |
                                 query[pos + 3U]);
  const std::size_t questionEnd = pos + 4U;

  if (outBuf != query) {
    std::memcpy(outBuf, query, questionEnd);
  }
  outBuf[2] = static_cast<std::uint8_t>(0x84U | (query[2] & 0x01U));  // QR=1, AA=1, preserve RD
  outBuf[3] = 0x00U;                                                   // RA=0, RCODE=0 (NOERROR)
  outBuf[4] = 0x00U;
  outBuf[5] = 0x01U;  // QDCOUNT=1
  outBuf[8] = 0x00U;
  outBuf[9] = 0x00U;   // NSCOUNT=0
  outBuf[10] = 0x00U;
  outBuf[11] = 0x00U;  // ARCOUNT=0

  if ((qType == 1U || qType == 255U) && (qClass == 1U || qClass == 255U)) {
    if (questionEnd + 16U > outCap) {
      return 0U;
    }
    outBuf[6] = 0x00U;
    outBuf[7] = 0x01U;  // ANCOUNT=1
    std::uint8_t* ans = outBuf + questionEnd;
    ans[0] = 0xC0U;
    ans[1] = 0x0CU;  // Name pointer -> QNAME at offset 12
    ans[2] = 0x00U;
    ans[3] = 0x01U;  // TYPE=A
    ans[4] = 0x00U;
    ans[5] = 0x01U;  // CLASS=IN
    ans[6] = 0x00U;
    ans[7] = 0x00U;
    ans[8] = 0x00U;
    ans[9] = 0x3CU;  // TTL=60s
    ans[10] = 0x00U;
    ans[11] = 0x04U;  // RDLENGTH=4
    ans[12] = softApIp[0];
    ans[13] = softApIp[1];
    ans[14] = softApIp[2];
    ans[15] = softApIp[3];
    return questionEnd + 16U;
  }

  // NODATA response for non-A queries (e.g. AAAA/HTTPS) so mobile clients fall back to A immediately.
  outBuf[6] = 0x00U;
  outBuf[7] = 0x00U;
  return questionEnd;
}

// --- ESP32 NVS Wi-Fi Storage & Portal Platform ---

#if defined(ARDUINO_ARCH_ESP32)

bool Esp32NvsWifiStorage::ensureInitialized() noexcept {
  if (initialized_) {
    return true;
  }
  // Never call nvs_flash_erase() on error; fail closed to protect application NVS data.
  const esp_err_t err = nvs_flash_init();
  if (err != ESP_OK) {
    return false;
  }
  initialized_ = true;
  return true;
}

StorageReadStatus Esp32NvsWifiStorage::loadBlob(std::uint8_t* outBuf,
                                                std::size_t outCap,
                                                std::size_t& outLen) noexcept {
  outLen = 0;
  if (outBuf == nullptr || outCap == 0U || !ensureInitialized()) {
    return StorageReadStatus::Error;
  }
  nvs_handle_t handle = 0;
  const esp_err_t openErr = nvs_open(kNamespace, NVS_READONLY, &handle);
  if (openErr == ESP_ERR_NVS_NOT_FOUND) {
    return StorageReadStatus::NotFound;
  }
  if (openErr != ESP_OK) {
    return StorageReadStatus::Error;
  }
  std::size_t required = 0;
  esp_err_t err = nvs_get_blob(handle, kKey, nullptr, &required);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    nvs_close(handle);
    return StorageReadStatus::NotFound;
  }
  if (err != ESP_OK || required == 0U || required > outCap) {
    nvs_close(handle);
    return StorageReadStatus::Error;
  }
  err = nvs_get_blob(handle, kKey, outBuf, &required);
  nvs_close(handle);
  if (err != ESP_OK) {
    secureZero(outBuf, outCap);
    return StorageReadStatus::Error;
  }
  outLen = required;
  return StorageReadStatus::Found;
}

Error Esp32NvsWifiStorage::saveBlob(const std::uint8_t* data, std::size_t len) noexcept {
  if (data == nullptr || len == 0U || !ensureInitialized()) {
    return Error::StorageFailed;
  }
  nvs_handle_t handle = 0;
  if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) {
    return Error::StorageFailed;
  }
  const esp_err_t setErr = nvs_set_blob(handle, kKey, data, len);
  const esp_err_t commitErr = (setErr == ESP_OK) ? nvs_commit(handle) : setErr;
  nvs_close(handle);
  return (setErr == ESP_OK && commitErr == ESP_OK) ? Error::Ok : Error::StorageFailed;
}

Error Esp32NvsWifiStorage::clearBlob() noexcept {
  if (!ensureInitialized()) {
    return Error::StorageFailed;
  }
  nvs_handle_t handle = 0;
  const esp_err_t openErr = nvs_open(kNamespace, NVS_READWRITE, &handle);
  if (openErr == ESP_ERR_NVS_NOT_FOUND) {
    return Error::Ok;
  }
  if (openErr != ESP_OK) {
    return Error::StorageFailed;
  }
  const esp_err_t eraseErr = nvs_erase_key(handle, kKey);
  if (eraseErr != ESP_OK && eraseErr != ESP_ERR_NVS_NOT_FOUND) {
    nvs_close(handle);
    return Error::StorageFailed;
  }
  const esp_err_t commitErr = nvs_commit(handle);
  nvs_close(handle);
  return (commitErr == ESP_OK) ? Error::Ok : Error::StorageFailed;
}

Esp32WiFiPortalPlatform::~Esp32WiFiPortalPlatform() noexcept {
  stopSoftAp();
  secureZero(httpRxBuf_, sizeof(httpRxBuf_));
}

std::uint64_t Esp32WiFiPortalPlatform::monotonicMs() noexcept {
  const std::int64_t us = esp_timer_get_time();
  return us > 0 ? static_cast<std::uint64_t>(us) / 1000ULL : 0ULL;
}

bool Esp32WiFiPortalPlatform::getChipSuffix(char* out, std::size_t cap) noexcept {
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

void Esp32WiFiPortalPlatform::getDiagnostics(DeviceDiagnostics& out) noexcept {
  out.clear();
  std::uint8_t mac[6]{};
  if (esp_efuse_mac_get_default(mac) == ESP_OK) {
    std::snprintf(out.chipId, sizeof(out.chipId), "%02X%02X%02X%02X%02X%02X",
                  static_cast<unsigned>(mac[0]), static_cast<unsigned>(mac[1]),
                  static_cast<unsigned>(mac[2]), static_cast<unsigned>(mac[3]),
                  static_cast<unsigned>(mac[4]), static_cast<unsigned>(mac[5]));
    std::snprintf(out.macAddress, sizeof(out.macAddress), "%02X:%02X:%02X:%02X:%02X:%02X",
                  static_cast<unsigned>(mac[0]), static_cast<unsigned>(mac[1]),
                  static_cast<unsigned>(mac[2]), static_cast<unsigned>(mac[3]),
                  static_cast<unsigned>(mac[4]), static_cast<unsigned>(mac[5]));
  }
  const char* model = ESP.getChipModel();
  copyBoundedString(out.chipModel, sizeof(out.chipModel),
                    model != nullptr ? std::string_view(model) : std::string_view("ESP32"));
  copyBoundedString(out.sdkVersion, sizeof(out.sdkVersion), "0.1.0");
  const char* idfVer = ESP.getSdkVersion();
  copyBoundedString(out.coreOrIdfVer, sizeof(out.coreOrIdfVer),
                    idfVer != nullptr ? std::string_view(idfVer) : std::string_view(""));
  out.cpuFreqMhz = ESP.getCpuFreqMHz();
  out.flashSize = ESP.getFlashChipSize();
  out.psramSize = ESP.getPsramSize();
  out.freeHeap = ESP.getFreeHeap();
  out.sketchSizeUsed = ESP.getSketchSize();
  out.sketchSizeTotal = out.sketchSizeUsed + ESP.getFreeSketchSpace();
  out.uptimeS = monotonicMs() / 1000ULL;

  const String apIp = WiFi.softAPIP().toString();
  copyBoundedString(out.softApIp, sizeof(out.softApIp),
                    std::string_view(apIp.c_str(), apIp.length()));
  const String staSsid = WiFi.SSID();
  copyBoundedString(out.staSsid, sizeof(out.staSsid),
                    std::string_view(staSsid.c_str(), staSsid.length()));
  if (WiFi.status() == WL_CONNECTED) {
    const String locIp = WiFi.localIP().toString();
    copyBoundedString(out.localIp, sizeof(out.localIp),
                      std::string_view(locIp.c_str(), locIp.length()));
    out.rssi = static_cast<int>(WiFi.RSSI());
  }
}

bool Esp32WiFiPortalPlatform::startSoftAp(const char* ssid, const char* password) noexcept {
  if (ssid == nullptr || ssid[0] == '\0') {
    return false;
  }
  WiFi.mode(WIFI_AP_STA);
  const bool started = WiFi.softAP(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr);
  if (!started) {
    return false;
  }
  (void)dnsUdp_.begin(53U);
  httpServer_.begin(portalPort_);
  apActive_ = true;
  return true;
}

void Esp32WiFiPortalPlatform::stopSoftAp() noexcept {
  if (!apActive_) {
    return;
  }
  dnsUdp_.stop();
  httpServer_.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive_ = false;
}

void Esp32WiFiPortalPlatform::startStaConnect(const char* ssid, const char* password) noexcept {
  if (ssid == nullptr || ssid[0] == '\0') {
    return;
  }
  WiFi.mode(apActive_ ? WIFI_AP_STA : WIFI_STA);
  WiFi.begin(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr);
}

void Esp32WiFiPortalPlatform::disconnectSta() noexcept {
  WiFi.disconnect(false);
}

bool Esp32WiFiPortalPlatform::isStaConnected() const noexcept {
  return WiFi.status() == WL_CONNECTED;
}

std::size_t Esp32WiFiPortalPlatform::scanNetworks(WifiScanEntry* outList,
                                                  std::size_t maxEntries) noexcept {
  if (outList == nullptr || maxEntries == 0U) {
    return 0U;
  }
  const std::int16_t found = WiFi.scanNetworks(false, false);
  if (found <= 0) {
    WiFi.scanDelete();
    return 0U;
  }
  std::size_t count = 0U;
  const std::size_t limit =
      (static_cast<std::size_t>(found) < maxEntries) ? static_cast<std::size_t>(found) : maxEntries;
  for (std::size_t i = 0; i < limit; ++i) {
    const auto idx = static_cast<std::uint8_t>(i);
    const String s = WiFi.SSID(idx);
    WifiScanEntry& entry = outList[count];
    entry = WifiScanEntry{};
    const std::size_t copyLen =
        (s.length() <= kMaxWifiSsidBytes) ? s.length() : kMaxWifiSsidBytes;
    if (copyLen > 0U) {
      std::memcpy(entry.ssid, s.c_str(), copyLen);
    }
    entry.ssid[copyLen] = '\0';
    entry.ssidLen = copyLen;
    entry.rssi = static_cast<int>(WiFi.RSSI(idx));
    copyBoundedString(entry.auth, sizeof(entry.auth), esp32AuthModeName(WiFi.encryptionType(idx)));
    ++count;
  }
  WiFi.scanDelete();
  return count;
}

void Esp32WiFiPortalPlatform::pollPortalHttp(PortalRequestHandler handler, void* ctx) noexcept {
  if (!apActive_) {
    return;
  }
  pollDnsServer();
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  WiFiClient client = httpServer_.accept();
#else
  WiFiClient client = httpServer_.available();
#endif
  if (client) {
    handleHttpClient(client, handler, ctx);
    client.stop();
  }
}

void Esp32WiFiPortalPlatform::setPortalPort(std::uint16_t port) noexcept {
  portalPort_ = (port != 0U) ? port : kDefaultPortalPort;
}

void Esp32WiFiPortalPlatform::log(LogLevel, const char* msg) noexcept {
  if (msg != nullptr) {
    Serial.println(msg);
  }
}

void Esp32WiFiPortalPlatform::yieldPlatform() noexcept {
  yield();
}

THINGSLINK_WIFI_NOINLINE void Esp32WiFiPortalPlatform::pollDnsServer() noexcept {
  static_assert(sizeof(respBuf_.body) >= kMaxDnsPacketBytes,
                "Portal response buffer must accommodate 512-byte DNS packet");
  const int pktLen = dnsUdp_.parsePacket();
  if (pktLen < 12) {
    if (pktLen > 0) {
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
      dnsUdp_.clear();
#else
      dnsUdp_.flush();
#endif
    }
    return;
  }
  auto* dnsScratch = reinterpret_cast<std::uint8_t*>(respBuf_.body);
  const std::size_t toRead =
      (static_cast<std::size_t>(pktLen) <= kMaxDnsPacketBytes)
          ? static_cast<std::size_t>(pktLen)
          : kMaxDnsPacketBytes;
  const int got = dnsUdp_.read(dnsScratch, toRead);
  if (got < 12) {
    respBuf_.clear();
    return;
  }
  const IPAddress apIp = WiFi.softAPIP();
  const std::uint8_t ipBytes[4] = {apIp[0], apIp[1], apIp[2], apIp[3]};
  const std::size_t replyLen =
      buildCaptiveDnsReply(dnsScratch, static_cast<std::size_t>(got), ipBytes,
                           dnsScratch, kMaxDnsPacketBytes);
  if (replyLen > 0U) {
    if (dnsUdp_.beginPacket(dnsUdp_.remoteIP(), dnsUdp_.remotePort()) != 0) {
      (void)dnsUdp_.write(dnsScratch, replyLen);
      (void)dnsUdp_.endPacket();
    }
  }
  respBuf_.clear();
}

THINGSLINK_WIFI_NOINLINE void Esp32WiFiPortalPlatform::writeHttpResponse(
    WiFiClient& client,
    int statusCode,
    const char* contentType,
    bool noStore,
    const char* redirectLocation,
    std::string_view body) noexcept {
  char hdr[256]{};
  const char* ct = (contentType != nullptr && contentType[0] != '\0')
                       ? contentType
                       : "application/json; charset=utf-8";
  int n = 0;
  if (redirectLocation != nullptr && redirectLocation[0] != '\0') {
    n = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: %.64s\r\n%sLocation: %.64s\r\n"
        "Content-Length: %lu\r\nConnection: close\r\n\r\n",
        statusCode, httpReasonPhrase(statusCode), ct,
        noStore ? "Cache-Control: no-store\r\n" : "",
        redirectLocation, static_cast<unsigned long>(body.size()));
  } else {
    n = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: %.64s\r\n%s"
        "Content-Length: %lu\r\nConnection: close\r\n\r\n",
        statusCode, httpReasonPhrase(statusCode), ct,
        noStore ? "Cache-Control: no-store\r\n" : "",
        static_cast<unsigned long>(body.size()));
  }
  if (n > 0 && static_cast<std::size_t>(n) < sizeof(hdr)) {
    (void)client.write(reinterpret_cast<const std::uint8_t*>(hdr), static_cast<std::size_t>(n));
  }
  if (!body.empty()) {
    std::size_t sent = 0U;
    while (sent < body.size() && client.connected()) {
      const std::size_t chunk = ((body.size() - sent) > 512U) ? 512U : (body.size() - sent);
      const std::size_t wrote =
          client.write(reinterpret_cast<const std::uint8_t*>(body.data() + sent), chunk);
      if (wrote == 0U) {
        break;
      }
      sent += wrote;
      yield();
    }
  }
}

THINGSLINK_WIFI_NOINLINE void Esp32WiFiPortalPlatform::handleHttpClient(
    WiFiClient& client,
    PortalRequestHandler handler,
    void* ctx) noexcept {
  auto cleanup = [&]() noexcept {
    secureZero(httpRxBuf_, sizeof(httpRxBuf_));
    respBuf_.clear();
  };

  if (handler == nullptr) {
    writeHttpResponse(client, 503, "application/json; charset=utf-8", true, nullptr,
                      "{\"ok\":false,\"error\":\"unavailable\"}");
    cleanup();
    return;
  }

  const std::uint64_t startMs = monotonicMs();
  std::size_t rxLen = 0U;
  ParsedPortalHttpHead head{};
  PortalHttpParseStatus status = PortalHttpParseStatus::Incomplete;

  while (rxLen < kMaxPortalRawHttpBytes) {
    const int avail = client.available();
    if (avail > 0) {
      const std::size_t want =
          (static_cast<std::size_t>(avail) < (kMaxPortalRawHttpBytes - rxLen))
              ? static_cast<std::size_t>(avail)
              : (kMaxPortalRawHttpBytes - rxLen);
      const int got = client.read(reinterpret_cast<std::uint8_t*>(httpRxBuf_ + rxLen), want);
      if (got > 0) {
        rxLen += static_cast<std::size_t>(got);
        status = parsePortalHttpHead(std::string_view(httpRxBuf_, rxLen),
                                     kMaxPortalPathBytes, head);
        if (status != PortalHttpParseStatus::Incomplete) {
          break;
        }
        continue;
      }
    }
    if (!client.connected()) {
      break;
    }
    if ((monotonicMs() - startMs) >= kHttpClientReadTimeoutMs) {
      break;
    }
    yield();
  }

  if (status == PortalHttpParseStatus::UriTooLong) {
    writeHttpResponse(client, 414, "application/json; charset=utf-8", true, nullptr,
                      "{\"ok\":false,\"error\":\"uri_too_long\"}");
    cleanup();
    return;
  }
  if (status == PortalHttpParseStatus::Incomplete && rxLen >= kMaxPortalRawHttpBytes) {
    writeHttpResponse(client, 431, "application/json; charset=utf-8", true, nullptr,
                      "{\"ok\":false,\"error\":\"headers_too_large\"}");
    cleanup();
    return;
  }
  if (status != PortalHttpParseStatus::Ok) {
    writeHttpResponse(client, 400, "application/json; charset=utf-8", true, nullptr,
                      "{\"ok\":false,\"error\":\"bad_request\"}");
    cleanup();
    return;
  }

  PortalHttpRequest req{};
  req.method = head.method;
  req.path = std::string_view(httpRxBuf_ + head.pathOffset, head.pathLen);

  if (req.method == PortalHttpMethod::Post) {
    req.rawBodyBytes = head.contentLength;
    if (head.contentLength <= kMaxPortalRequestBodyBytes) {
      if (head.contentLength > (kMaxPortalRawHttpBytes - head.headerEndOffset)) {
        writeHttpResponse(client, 431, "application/json; charset=utf-8", true, nullptr,
                          "{\"ok\":false,\"error\":\"headers_too_large\"}");
        cleanup();
        return;
      }
      const std::size_t needed = head.headerEndOffset + head.contentLength;
      while (rxLen < needed && rxLen < kMaxPortalRawHttpBytes) {
        const int avail = client.available();
        if (avail > 0) {
          const std::size_t want =
              (static_cast<std::size_t>(avail) < (needed - rxLen))
                  ? static_cast<std::size_t>(avail)
                  : (needed - rxLen);
          const int got = client.read(reinterpret_cast<std::uint8_t*>(httpRxBuf_ + rxLen), want);
          if (got > 0) {
            rxLen += static_cast<std::size_t>(got);
            continue;
          }
        }
        if (!client.connected()) {
          break;
        }
        if ((monotonicMs() - startMs) >= kHttpClientReadTimeoutMs) {
          break;
        }
        yield();
      }
      if (rxLen < needed) {
        writeHttpResponse(client, 400, "application/json; charset=utf-8", true, nullptr,
                          "{\"ok\":false,\"error\":\"incomplete_body\"}");
        cleanup();
        return;
      }
      req.body = std::string_view(httpRxBuf_ + head.headerEndOffset, head.contentLength);
    }
  }

  respBuf_.clear();
  handler(req, respBuf_, ctx);
  secureZero(httpRxBuf_, sizeof(httpRxBuf_));

  writeHttpResponse(client, respBuf_.statusCode, respBuf_.contentType, respBuf_.noStore,
                    respBuf_.redirectLocation, respBuf_.bodyView());
  respBuf_.clear();
}

#elif defined(ARDUINO_ARCH_ESP8266)

bool Esp8266LittleFsWifiStorage::ensureMounted() noexcept {
  if (mounted_) {
    return true;
  }
  // Security/safety red line: NEVER auto-format existing application filesystem on mount error.
  LittleFSConfig cfg;
  cfg.setAutoFormat(false);
  LittleFS.setConfig(cfg);
  if (!LittleFS.begin()) {
    return false;
  }
  mounted_ = true;
  return true;
}

StorageReadStatus Esp8266LittleFsWifiStorage::loadBlob(std::uint8_t* outBuf,
                                                       std::size_t outCap,
                                                       std::size_t& outLen) noexcept {
  outLen = 0;
  if (outBuf == nullptr || outCap == 0U || !ensureMounted()) {
    return StorageReadStatus::Error;
  }
  if (!LittleFS.exists(kPath)) {
    return StorageReadStatus::NotFound;
  }
  File f = LittleFS.open(kPath, "r");
  if (!f) {
    return StorageReadStatus::Error;
  }
  const std::size_t sz = f.size();
  if (sz == 0U || sz > outCap) {
    f.close();
    return StorageReadStatus::Error;
  }
  const std::size_t rd = f.read(outBuf, sz);
  f.close();
  if (rd != sz) {
    secureZero(outBuf, outCap);
    return StorageReadStatus::Error;
  }
  outLen = rd;
  return StorageReadStatus::Found;
}

Error Esp8266LittleFsWifiStorage::saveBlob(const std::uint8_t* data, std::size_t len) noexcept {
  if (data == nullptr || len == 0U || !ensureMounted()) {
    return Error::StorageFailed;
  }
  File wf = LittleFS.open(kTmpPath, "w");
  if (!wf) {
    return Error::StorageFailed;
  }
  const std::size_t written = wf.write(data, len);
  wf.flush();
  wf.close();
  if (written != len) {
    (void)LittleFS.remove(kTmpPath);
    return Error::StorageFailed;
  }

  File rf = LittleFS.open(kTmpPath, "r");
  if (!rf || rf.size() != len) {
    if (rf) {
      rf.close();
    }
    (void)LittleFS.remove(kTmpPath);
    return Error::StorageFailed;
  }
  std::uint8_t chunk[64]{};
  std::size_t verified = 0U;
  bool match = true;
  while (verified < len) {
    const std::size_t want = ((len - verified) < sizeof(chunk)) ? (len - verified) : sizeof(chunk);
    const std::size_t got = rf.read(chunk, want);
    if (got != want || std::memcmp(chunk, data + verified, want) != 0) {
      match = false;
      break;
    }
    verified += want;
  }
  secureZero(chunk, sizeof(chunk));
  rf.close();

  if (!match || !LittleFS.rename(kTmpPath, kPath)) {
    (void)LittleFS.remove(kTmpPath);
    return Error::StorageFailed;
  }
  return Error::Ok;
}

Error Esp8266LittleFsWifiStorage::clearBlob() noexcept {
  if (!ensureMounted()) {
    return Error::StorageFailed;
  }
  bool ok = true;
  if (LittleFS.exists(kTmpPath) && !LittleFS.remove(kTmpPath)) {
    ok = false;
  }
  if (LittleFS.exists(kPath) && !LittleFS.remove(kPath)) {
    ok = false;
  }
  if (!ok || LittleFS.exists(kPath) || LittleFS.exists(kTmpPath)) {
    return Error::StorageFailed;
  }
  return Error::Ok;
}

Esp8266WiFiPortalPlatform* Esp8266WiFiPortalPlatform::activeInstance_ = nullptr;

Esp8266WiFiPortalPlatform::~Esp8266WiFiPortalPlatform() noexcept {
  stopSoftAp();
  secureZero(reqBodyBuf_, sizeof(reqBodyBuf_));
}

std::uint64_t Esp8266WiFiPortalPlatform::monotonicMs() noexcept {
  const std::uint32_t cur = static_cast<std::uint32_t>(millis());
  if (cur < lastMillis32_) {
    monotonicBaseMs_ += 0x100000000ULL;
  }
  lastMillis32_ = cur;
  return monotonicBaseMs_ + static_cast<std::uint64_t>(cur);
}

bool Esp8266WiFiPortalPlatform::getChipSuffix(char* out, std::size_t cap) noexcept {
  if (out == nullptr || cap < 7U) {
    return false;
  }
  std::uint8_t mac[6]{};
  WiFi.macAddress(mac);
  std::snprintf(out, cap, "%02X%02X%02X",
                static_cast<unsigned>(mac[3]),
                static_cast<unsigned>(mac[4]),
                static_cast<unsigned>(mac[5]));
  return true;
}

void Esp8266WiFiPortalPlatform::getDiagnostics(DeviceDiagnostics& out) noexcept {
  out.clear();
  std::uint8_t mac[6]{};
  WiFi.macAddress(mac);
  std::snprintf(out.chipId, sizeof(out.chipId), "%06X",
                static_cast<unsigned>(ESP.getChipId()));
  std::snprintf(out.macAddress, sizeof(out.macAddress), "%02X:%02X:%02X:%02X:%02X:%02X",
                static_cast<unsigned>(mac[0]), static_cast<unsigned>(mac[1]),
                static_cast<unsigned>(mac[2]), static_cast<unsigned>(mac[3]),
                static_cast<unsigned>(mac[4]), static_cast<unsigned>(mac[5]));
  copyBoundedString(out.chipModel, sizeof(out.chipModel), "ESP8266");
  copyBoundedString(out.sdkVersion, sizeof(out.sdkVersion), "0.1.0");
  const String coreVer = ESP.getFullVersion();
  copyBoundedString(out.coreOrIdfVer, sizeof(out.coreOrIdfVer),
                    std::string_view(coreVer.c_str(), coreVer.length()));
  out.cpuFreqMhz = static_cast<std::uint32_t>(ESP.getCpuFreqMHz());
  out.flashSize = ESP.getFlashChipRealSize();
  out.psramSize = 0U;
  out.freeHeap = ESP.getFreeHeap();
  out.sketchSizeUsed = ESP.getSketchSize();
  out.sketchSizeTotal = out.sketchSizeUsed + ESP.getFreeSketchSpace();
  out.uptimeS = monotonicMs() / 1000ULL;

  const String apIp = WiFi.softAPIP().toString();
  copyBoundedString(out.softApIp, sizeof(out.softApIp),
                    std::string_view(apIp.c_str(), apIp.length()));
  const String staSsid = WiFi.SSID();
  copyBoundedString(out.staSsid, sizeof(out.staSsid),
                    std::string_view(staSsid.c_str(), staSsid.length()));
  if (WiFi.status() == WL_CONNECTED) {
    const String locIp = WiFi.localIP().toString();
    copyBoundedString(out.localIp, sizeof(out.localIp),
                      std::string_view(locIp.c_str(), locIp.length()));
    out.rssi = static_cast<int>(WiFi.RSSI());
  }
}

bool Esp8266WiFiPortalPlatform::startSoftAp(const char* ssid, const char* password) noexcept {
  if (ssid == nullptr || ssid[0] == '\0') {
    return false;
  }
  WiFi.mode(WIFI_AP_STA);
  const bool started =
      WiFi.softAP(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr);
  if (!started) {
    return false;
  }
  if (!serverConfigured_) {
    server_.onNotFound(&Esp8266WiFiPortalPlatform::onHttpNotFound);
    serverConfigured_ = true;
  }
  dns_.start(53U, "*", WiFi.softAPIP());
  server_.begin(portalPort_);
  apActive_ = true;
  return true;
}

void Esp8266WiFiPortalPlatform::stopSoftAp() noexcept {
  if (!apActive_) {
    return;
  }
  dns_.stop();
  server_.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive_ = false;
}

void Esp8266WiFiPortalPlatform::startStaConnect(const char* ssid, const char* password) noexcept {
  if (ssid == nullptr || ssid[0] == '\0') {
    return;
  }
  WiFi.mode(apActive_ ? WIFI_AP_STA : WIFI_STA);
  WiFi.begin(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr);
}

void Esp8266WiFiPortalPlatform::disconnectSta() noexcept {
  WiFi.disconnect(false);
}

bool Esp8266WiFiPortalPlatform::isStaConnected() const noexcept {
  return WiFi.status() == WL_CONNECTED;
}

std::size_t Esp8266WiFiPortalPlatform::scanNetworks(WifiScanEntry* outList,
                                                    std::size_t maxEntries) noexcept {
  if (outList == nullptr || maxEntries == 0U) {
    return 0U;
  }
  const std::int8_t found = WiFi.scanNetworks(false, false);
  if (found <= 0) {
    WiFi.scanDelete();
    return 0U;
  }
  std::size_t count = 0U;
  const std::size_t limit =
      (static_cast<std::size_t>(found) < maxEntries) ? static_cast<std::size_t>(found) : maxEntries;
  for (std::size_t i = 0; i < limit; ++i) {
    const auto idx = static_cast<std::uint8_t>(i);
    const String s = WiFi.SSID(idx);
    WifiScanEntry& entry = outList[count];
    entry = WifiScanEntry{};
    const std::size_t copyLen =
        (s.length() <= kMaxWifiSsidBytes) ? s.length() : kMaxWifiSsidBytes;
    if (copyLen > 0U) {
      std::memcpy(entry.ssid, s.c_str(), copyLen);
    }
    entry.ssid[copyLen] = '\0';
    entry.ssidLen = copyLen;
    entry.rssi = static_cast<int>(WiFi.RSSI(idx));
    copyBoundedString(entry.auth, sizeof(entry.auth), esp8266AuthModeName(WiFi.encryptionType(idx)));
    ++count;
  }
  WiFi.scanDelete();
  return count;
}

void Esp8266WiFiPortalPlatform::pollPortalHttp(PortalRequestHandler handler, void* ctx) noexcept {
  if (!apActive_) {
    return;
  }
  dns_.processNextRequest();
  activeHandler_ = handler;
  activeCtx_ = ctx;
  activeInstance_ = this;
  server_.handleClient();
  activeInstance_ = nullptr;
  activeHandler_ = nullptr;
  activeCtx_ = nullptr;
}

void Esp8266WiFiPortalPlatform::setPortalPort(std::uint16_t port) noexcept {
  portalPort_ = (port != 0U) ? port : kDefaultPortalPort;
}

void Esp8266WiFiPortalPlatform::log(LogLevel, const char* msg) noexcept {
  if (msg != nullptr) {
    Serial.println(msg);
  }
}

void Esp8266WiFiPortalPlatform::yieldPlatform() noexcept {
  yield();
}

void Esp8266WiFiPortalPlatform::onHttpNotFound() noexcept {
  if (activeInstance_ != nullptr) {
    activeInstance_->dispatchActiveHttpRequest();
  }
}

void Esp8266WiFiPortalPlatform::dispatchActiveHttpRequest() noexcept {
  if (activeHandler_ == nullptr) {
    server_.send(503, "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"unavailable\"}");
    return;
  }

  PortalHttpRequest req{};
  const HTTPMethod m = server_.method();
  if (m == HTTP_GET) {
    req.method = PortalHttpMethod::Get;
  } else if (m == HTTP_POST) {
    req.method = PortalHttpMethod::Post;
  } else {
    req.method = PortalHttpMethod::Other;
  }

  const String uri = server_.uri();
  if (uri.length() >= sizeof(reqPathBuf_)) {
    static constexpr char kUriTooLong[] = "{\"ok\":false,\"error\":\"uri_too_long\"}";
    server_.sendHeader("Cache-Control", "no-store");
    server_.send_P(414, "application/json; charset=utf-8", kUriTooLong, sizeof(kUriTooLong) - 1U);
    return;
  }
  const std::size_t uriCopy = uri.length();
  if (uriCopy > 0U) {
    std::memcpy(reqPathBuf_, uri.c_str(), uriCopy);
  }
  reqPathBuf_[uriCopy] = '\0';
  req.path = std::string_view(reqPathBuf_, uriCopy);

  if (req.method == PortalHttpMethod::Post) {
    const String rawBody = server_.arg("plain");
    req.rawBodyBytes = rawBody.length();
    const std::size_t bodyCopy =
        (rawBody.length() <= kMaxPortalRequestBodyBytes)
            ? rawBody.length()
            : kMaxPortalRequestBodyBytes;
    if (bodyCopy > 0U) {
      std::memcpy(reqBodyBuf_, rawBody.c_str(), bodyCopy);
    }
    reqBodyBuf_[bodyCopy] = '\0';
    req.body = std::string_view(reqBodyBuf_, bodyCopy);
  }

  respBuf_.clear();
  activeHandler_(req, respBuf_, activeCtx_);
  secureZero(reqBodyBuf_, sizeof(reqBodyBuf_));

  if (respBuf_.noStore) {
    server_.sendHeader("Cache-Control", "no-store");
  }
  if (respBuf_.redirectLocation[0] != '\0') {
    server_.sendHeader("Location", respBuf_.redirectLocation);
  }
  const std::string_view outBody = respBuf_.bodyView();
  server_.send_P(respBuf_.statusCode, respBuf_.contentType,
                 outBody.empty() ? "" : outBody.data(), outBody.size());
  respBuf_.clear();
}

#endif  // defined(ARDUINO_ARCH_ESP32) / defined(ARDUINO_ARCH_ESP8266)

// --- ThingsLinkWiFiManager ---

ThingsLinkWiFiManager::ThingsLinkWiFiManager(const char* apPrefix,
                                             const char* apPassword) noexcept {
#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
  platform_ = &ownedPlatform_;
  storage_ = &ownedStorage_;
#endif
  initApConfig(apPrefix, apPassword);
}

ThingsLinkWiFiManager::ThingsLinkWiFiManager(IWiFiPortalPlatform* platform,
                                             IWiFiStorage* storage,
                                             const char* apPrefix,
                                             const char* apPassword) noexcept
    : platform_(platform), storage_(storage) {
  initApConfig(apPrefix, apPassword);
}

ThingsLinkWiFiManager::~ThingsLinkWiFiManager() noexcept {
  if (holdsProvisioningLock_) {
    ThingsLinkProvisioningLock::release(ProvisioningTransport::SoftAp);
    holdsProvisioningLock_ = false;
  }
  savedWifi_.clear();
  scratchWifi_.clear();
  secureZero(apPassword_, sizeof(apPassword_));
}

void ThingsLinkWiFiManager::initApConfig(const char* apPrefix, const char* apPassword) noexcept {
  const std::string_view prefix =
      (apPrefix != nullptr && apPrefix[0] != '\0') ? std::string_view(apPrefix)
                                                   : std::string_view("ThingsLink");
  copyBoundedString(apPrefix_, sizeof(apPrefix_), prefix);
  secureZero(apPassword_, sizeof(apPassword_));
  apPasswordInvalid_ = false;
  if (apPassword != nullptr && apPassword[0] != '\0') {
    const std::string_view passView(apPassword);
    if (passView.size() < 8U || passView.size() > 63U ||
        hasControlOrNul(passView) || !isValidUtf8(passView)) {
      apPasswordInvalid_ = true;
      return;
    }
    std::memcpy(apPassword_, passView.data(), passView.size());
    apPassword_[passView.size()] = '\0';
  }
}

void ThingsLinkWiFiManager::buildApSsid() noexcept {
  char suffix[16]{};
  if (platform_ == nullptr || !platform_->getChipSuffix(suffix, sizeof(suffix)) ||
      suffix[0] == '\0') {
    copyBoundedString(suffix, sizeof(suffix), "000000");
  }
  const std::size_t maxLen = sizeof(apSsid_) - 1U;
  std::size_t pos = 0U;
  const std::size_t prefixLen = std::strlen(apPrefix_);
  const std::size_t prefixCopy = (prefixLen < maxLen) ? prefixLen : maxLen;
  if (prefixCopy > 0U) {
    std::memcpy(apSsid_, apPrefix_, prefixCopy);
    pos += prefixCopy;
  }
  if (pos < maxLen) {
    apSsid_[pos++] = '_';
  }
  const std::size_t suffixLen = std::strlen(suffix);
  const std::size_t rem = maxLen - pos;
  const std::size_t suffixCopy = (suffixLen < rem) ? suffixLen : rem;
  if (suffixCopy > 0U) {
    std::memcpy(apSsid_ + pos, suffix, suffixCopy);
    pos += suffixCopy;
  }
  apSsid_[pos] = '\0';
}

void ThingsLinkWiFiManager::logDebug(LogLevel level, const char* msg) const noexcept {
  if (debugEnabled_ && platform_ != nullptr && msg != nullptr) {
    platform_->log(level, msg);
  }
}

void ThingsLinkWiFiManager::linkMQTTClient(ThingsLinkMQTT* client) noexcept {
  mqttClient_ = client;
  if (mqttClient_ != nullptr) {
    mqttClient_->setExternalWiFiManagement(true);
  }
}

void ThingsLinkWiFiManager::setPlatform(IWiFiPortalPlatform* platform) noexcept {
  platform_ = platform;
  if (platform_ != nullptr) {
    platform_->setPortalPort(portalPort_);
  }
}

void ThingsLinkWiFiManager::setStorage(IWiFiStorage* storage) noexcept {
  storage_ = storage;
}

void ThingsLinkWiFiManager::setConnectTimeout(std::uint32_t seconds) noexcept {
  const std::uint32_t clamped = (seconds == 0U) ? 1U : ((seconds > 300U) ? 300U : seconds);
  connectTimeoutMs_ = clamped * 1000U;
  wifiRetry_ = ThingsLinkWiFiRetry(connectTimeoutMs_);
}

void ThingsLinkWiFiManager::setMinimumSignalQuality(int quality) noexcept {
  if (quality < 0) {
    minSignalQuality_ = 0;
  } else if (quality > 100) {
    minSignalQuality_ = 100;
  } else {
    minSignalQuality_ = quality;
  }
}

void ThingsLinkWiFiManager::setPortalPort(std::uint16_t port) noexcept {
  portalPort_ = (port != 0U) ? port : kDefaultPortalPort;
  if (platform_ != nullptr) {
    platform_->setPortalPort(portalPort_);
  }
}

const char* ThingsLinkWiFiManager::provisioningModeName() const noexcept {
  if (mqttClient_ == nullptr) {
    return "none";
  }
  switch (mqttClient_->provisioningMode()) {
    case ProvisioningMode::DirectV2:
    case ProvisioningMode::DirectLegacy:
      return "direct";
    case ProvisioningMode::ProjectCertificate:
      return "project";
    case ProvisioningMode::ProductSecret:
      return "product";
    case ProvisioningMode::None:
    default:
      return "none";
  }
}

const char* ThingsLinkWiFiManager::staStatusName() const noexcept {
  if (platform_ != nullptr && platform_->isStaConnected()) {
    return "connected";
  }
  switch (portalStaStatus_) {
    case PortalStaStatus::Connecting:
      return "connecting";
    case PortalStaStatus::Connected:
      return "connected";
    case PortalStaStatus::Failed:
      return "failed";
    case PortalStaStatus::Idle:
    default:
      return "idle";
  }
}

Error ThingsLinkWiFiManager::begin() noexcept {
  if (platform_ == nullptr) {
    lastError_ = Error::Unsupported;
    return lastError_;
  }

  platform_->setPortalPort(portalPort_);
  buildApSsid();
  wifiRetry_ = ThingsLinkWiFiRetry(connectTimeoutMs_);
  const std::uint64_t nowMs = platform_->monotonicMs();
  wifiRetry_.setSeed(static_cast<std::uint32_t>(nowMs ^ 0xA5A55A5AULL));

  savedWifi_.clear();
  hasSavedCredentials_ = false;
  portalConnectPending_ = false;
  pendingPortalClose_ = false;
  portalCloseScheduled_ = false;
  saveConfigNotified_ = false;
  portalCloseAtMs_ = 0ULL;
  portalStaStatus_ = PortalStaStatus::Idle;
  lastError_ = Error::Ok;

  StorageReadStatus loadStatus = StorageReadStatus::NotFound;
  if (storage_ != nullptr) {
    loadStatus = ThingsLinkWifiStorage::load(*storage_, savedWifi_);
  } else {
    loadStatus = StorageReadStatus::Error;
  }

  if (loadStatus == StorageReadStatus::Found) {
    hasSavedCredentials_ = true;
    portalActive_ = false;
    logDebug(LogLevel::Info, "wifi-mgr: loaded persisted wifi credentials, staying in STA mode");
    const ThingsLinkWiFiRetry::Action act =
        wifiRetry_.tick(static_cast<std::uint32_t>(nowMs), platform_->isStaConnected());
    if (act == ThingsLinkWiFiRetry::Action::Connect) {
      platform_->startStaConnect(savedWifi_.ssid, savedWifi_.password);
    }
    return Error::Ok;
  }

  if (loadStatus == StorageReadStatus::Error) {
    // Do NOT silently erase storage on read corruption; record error and open portal for recovery.
    savedWifi_.clear();
    hasSavedCredentials_ = false;
    lastError_ = Error::StorageFailed;
    logDebug(LogLevel::Warn, "wifi-mgr: storage read error (not erased), opening config portal");
  } else {
    logDebug(LogLevel::Info, "wifi-mgr: no saved wifi credentials, opening config portal");
  }

  const Error apErr = startConfigPortal();
  if (apErr != Error::Ok) {
    return apErr;
  }

  if (blockingPortal_) {
    while (portalActive_) {
      process();
      platform_->yieldPlatform();
    }
  }
  return (loadStatus == StorageReadStatus::Error) ? Error::StorageFailed : Error::Ok;
}

Error ThingsLinkWiFiManager::startConfigPortal() noexcept {
  if (apPasswordInvalid_) {
    lastError_ = Error::InvalidCredentials;
    logDebug(LogLevel::Error, "wifi-mgr: invalid SoftAP WPA2 password (must be empty or 8..63 bytes)");
    return lastError_;
  }
  if (platform_ == nullptr) {
    lastError_ = Error::Unsupported;
    return lastError_;
  }
  if (apSsid_[0] == '\0') {
    buildApSsid();
  }
  if (portalActive_) {
    return Error::Ok;
  }
  if (!holdsProvisioningLock_) {
    if (!ThingsLinkProvisioningLock::tryAcquire(ProvisioningTransport::SoftAp)) {
      lastError_ = Error::Busy;
      logDebug(LogLevel::Warn, "wifi-mgr: provisioning lock busy (another transport active)");
      return lastError_;
    }
    holdsProvisioningLock_ = true;
  }
  platform_->setPortalPort(portalPort_);
  const char* apPass = (apPassword_[0] != '\0') ? apPassword_ : nullptr;
  if (!platform_->startSoftAp(apSsid_, apPass)) {
    if (holdsProvisioningLock_) {
      ThingsLinkProvisioningLock::release(ProvisioningTransport::SoftAp);
      holdsProvisioningLock_ = false;
    }
    lastError_ = Error::TransportFailed;
    logDebug(LogLevel::Error, "wifi-mgr: failed to start SoftAP");
    return lastError_;
  }
  portalActive_ = true;
  portalStartedMs_ = platform_->monotonicMs();
  portalConnectPending_ = false;
  pendingPortalClose_ = false;
  portalCloseScheduled_ = false;
  saveConfigNotified_ = false;
  portalCloseAtMs_ = 0ULL;
  portalStaStatus_ =
      platform_->isStaConnected() ? PortalStaStatus::Connected : PortalStaStatus::Idle;
  logDebug(LogLevel::Info, "wifi-mgr: SoftAP config portal started");
  if (apStartedCb_ != nullptr) {
    apStartedCb_(apStartedCtx_);
  }
  return Error::Ok;
}

void ThingsLinkWiFiManager::stopConfigPortal() noexcept {
  const bool wasActive = portalActive_;
  if (wasActive && platform_ != nullptr) {
    platform_->stopSoftAp();
  }
  portalActive_ = false;
  portalConnectPending_ = false;
  pendingPortalClose_ = false;
  portalCloseScheduled_ = false;
  saveConfigNotified_ = false;
  portalCloseAtMs_ = 0ULL;
  if (holdsProvisioningLock_) {
    ThingsLinkProvisioningLock::release(ProvisioningTransport::SoftAp);
    holdsProvisioningLock_ = false;
  }
  if (wasActive) {
    logDebug(LogLevel::Info, "wifi-mgr: SoftAP config portal stopped");
  }
}

Error ThingsLinkWiFiManager::resetSettingsInternal(bool startPortalAfter) noexcept {
  if (platform_ != nullptr) {
    platform_->disconnectSta();
  }
  savedWifi_.clear();
  scratchWifi_.clear();
  hasSavedCredentials_ = false;
  portalConnectPending_ = false;
  pendingPortalClose_ = false;
  portalCloseScheduled_ = false;
  saveConfigNotified_ = false;
  portalCloseAtMs_ = 0ULL;
  portalStaStatus_ = PortalStaStatus::Idle;
  wifiRetry_.reset();

  Error err = Error::Ok;
  if (storage_ != nullptr) {
    err = ThingsLinkWifiStorage::clear(*storage_);
  }
  lastError_ = err;
  logDebug(LogLevel::Info, "wifi-mgr: saved wifi settings cleared");

  if (configResetCb_ != nullptr) {
    configResetCb_(configResetCtx_);
  }

  if (startPortalAfter && !portalActive_ && platform_ != nullptr) {
    const Error apErr = startConfigPortal();
    if (err == Error::Ok) {
      err = apErr;
    }
  }
  return err;
}

Error ThingsLinkWiFiManager::resetSettings() noexcept {
  return resetSettingsInternal(true);
}

void ThingsLinkWiFiManager::process() noexcept {
  if (platform_ == nullptr) {
    return;
  }
  const std::uint64_t nowMs = platform_->monotonicMs();

  if (portalActive_) {
    platform_->pollPortalHttp(&ThingsLinkWiFiManager::portalRequestThunk, this);

    if (pendingPortalClose_) {
      pendingPortalClose_ = false;
      if (!saveConfigNotified_) {
        saveConfigNotified_ = true;
        if (saveConfigCb_ != nullptr) {
          saveConfigCb_(saveConfigCtx_);
        }
      }
      if (!portalActive_) {
        return;
      }
      if (portalCloseGraceMs_ == 0U) {
        stopConfigPortal();
        return;
      }
      const std::uint64_t grace = static_cast<std::uint64_t>(portalCloseGraceMs_);
      portalCloseScheduled_ = true;
      portalCloseAtMs_ = (grace > std::numeric_limits<std::uint64_t>::max() - nowMs)
                             ? std::numeric_limits<std::uint64_t>::max()
                             : (nowMs + grace);
    }

    if (portalConnectPending_) {
      if (platform_->isStaConnected()) {
        portalConnectPending_ = false;
        portalStaStatus_ = PortalStaStatus::Connected;
        wifiRetry_.reset();
        (void)wifiRetry_.tick(static_cast<std::uint32_t>(nowMs), true);
        if (!saveConfigNotified_) {
          saveConfigNotified_ = true;
          if (saveConfigCb_ != nullptr) {
            saveConfigCb_(saveConfigCtx_);
          }
        }
        if (!portalActive_) {
          return;
        }
        if (portalCloseGraceMs_ == 0U) {
          logDebug(LogLevel::Info, "wifi-mgr: STA connected after portal save, closing SoftAP");
          stopConfigPortal();
          return;
        }
        const std::uint64_t grace = static_cast<std::uint64_t>(portalCloseGraceMs_);
        portalCloseScheduled_ = true;
        portalCloseAtMs_ = (grace > std::numeric_limits<std::uint64_t>::max() - nowMs)
                               ? std::numeric_limits<std::uint64_t>::max()
                               : (nowMs + grace);
        logDebug(LogLevel::Info,
                 "wifi-mgr: STA connected after portal save, closing SoftAP after grace period");
      } else if (nowMs >= portalConnectStartMs_ &&
                 (nowMs - portalConnectStartMs_) >= static_cast<std::uint64_t>(connectTimeoutMs_)) {
        portalConnectPending_ = false;
        portalStaStatus_ = PortalStaStatus::Failed;
        lastError_ = Error::TransportFailed;
        platform_->disconnectSta();
        logDebug(LogLevel::Warn, "wifi-mgr: STA connect timed out during portal provisioning");
      }
    }

    if (portalCloseScheduled_ && nowMs >= portalCloseAtMs_) {
      logDebug(LogLevel::Info, "wifi-mgr: close grace period elapsed, closing SoftAP");
      stopConfigPortal();
      return;
    }

    if (portalActive_ && portalTimeoutSec_ > 0U && !portalConnectPending_ &&
        !portalCloseScheduled_) {
      const std::uint64_t timeoutMs = static_cast<std::uint64_t>(portalTimeoutSec_) * 1000ULL;
      if (nowMs >= portalStartedMs_ && (nowMs - portalStartedMs_) >= timeoutMs) {
        logDebug(LogLevel::Info, "wifi-mgr: config portal timeout reached, closing SoftAP");
        stopConfigPortal();
      }
    }
    return;
  }

  // Non-portal STA background reconnection: NEVER reopen SoftAP when router is offline!
  if (!hasSavedCredentials_) {
    return;
  }
  const bool connected = platform_->isStaConnected();
  const ThingsLinkWiFiRetry::Action act =
      wifiRetry_.tick(static_cast<std::uint32_t>(nowMs), connected);
  if (act == ThingsLinkWiFiRetry::Action::Connect) {
    logDebug(LogLevel::Info, "wifi-mgr: starting STA reconnect attempt");
    platform_->startStaConnect(savedWifi_.ssid, savedWifi_.password);
  } else if (act == ThingsLinkWiFiRetry::Action::Disconnect) {
    logDebug(LogLevel::Warn, "wifi-mgr: STA connect attempt timed out, backing off");
    platform_->disconnectSta();
  }
}

void ThingsLinkWiFiManager::portalRequestThunk(const PortalHttpRequest& req,
                                               PortalHttpResponse& resp,
                                               void* ctx) noexcept {
  auto* self = static_cast<ThingsLinkWiFiManager*>(ctx);
  if (self != nullptr) {
    self->handleHttpRequest(req, resp);
  }
}

// --- Portal HTTP route handlers (each noinline to keep stack frames well under 512 bytes) ---

THINGSLINK_WIFI_NOINLINE void ThingsLinkWiFiManager::handleCaptiveProbe(
    PortalHttpResponse& resp) noexcept {
  diagBuf_.clear();
  if (platform_ != nullptr) {
    platform_->getDiagnostics(diagBuf_);
  }
  const char* apIp = (diagBuf_.softApIp[0] != '\0') ? diagBuf_.softApIp : "192.168.4.1";
  resp.clear();
  resp.statusCode = 302;
  resp.contentType = "text/plain; charset=utf-8";
  resp.noStore = true;
  std::snprintf(resp.redirectLocation, sizeof(resp.redirectLocation), "http://%s/", apIp);
  resp.bodyLen = 0;
  resp.body[0] = '\0';
}

THINGSLINK_WIFI_NOINLINE void ThingsLinkWiFiManager::handleApiInfo(
    PortalHttpResponse& resp) noexcept {
  resp.clear();
  diagBuf_.clear();
  if (platform_ != nullptr) {
    platform_->getDiagnostics(diagBuf_);
  }
  const std::string_view devKey =
      (mqttClient_ != nullptr) ? mqttClient_->getDeviceKey() : std::string_view{};
  const std::string_view sdkVer =
      (diagBuf_.sdkVersion[0] != '\0') ? std::string_view(diagBuf_.sdkVersion)
                                       : std::string_view("0.1.0");
  const bool wifiConn = (platform_ != nullptr) && platform_->isStaConnected();
  const std::string_view staSsid =
      (diagBuf_.staSsid[0] != '\0') ? std::string_view(diagBuf_.staSsid)
                                    : std::string_view(savedWifi_.ssid);

  // Strict public-only allowlist per THINGSLINK_ESP_SDK_DESIGN.md §5 (zero secrets).
  JsonBufWriter w(resp.body, kMaxPortalResponseBodyBytes);
  w.appendChar('{');
  w.appendFieldStr("device_key", devKey, true);
  w.appendFieldStr("chip_id", diagBuf_.chipId);
  w.appendFieldStr("chip_model", diagBuf_.chipModel);
  w.appendFieldStr("sdk_version", sdkVer);
  w.appendFieldStr("core_or_idf_ver", diagBuf_.coreOrIdfVer);
  w.appendFieldU64("cpu_freq_mhz", diagBuf_.cpuFreqMhz);
  w.appendFieldU64("flash_size", diagBuf_.flashSize);
  w.appendFieldU64("psram_size", diagBuf_.psramSize);
  w.appendFieldU64("free_heap", diagBuf_.freeHeap);
  w.appendFieldU64("sketch_size_used", diagBuf_.sketchSizeUsed);
  w.appendFieldU64("sketch_size_total", diagBuf_.sketchSizeTotal);
  w.appendFieldU64("uptime_s", diagBuf_.uptimeS);
  w.appendFieldStr("mac_address", diagBuf_.macAddress);
  w.appendFieldStr("soft_ap_ip", diagBuf_.softApIp);
  w.appendFieldBool("wifi_connected", wifiConn);
  w.appendFieldStr("sta_ssid", staSsid);
  w.appendFieldStr("local_ip", diagBuf_.localIp);
  w.appendFieldI64("rssi", diagBuf_.rssi);
  w.appendFieldU64("last_err", static_cast<std::uint64_t>(lastError_));
  w.appendFieldStr("provisioning_mode", provisioningModeName());
  w.appendChar('}');
  if (w.failed) {
    setJsonErrorResponse(resp, 500, "response_too_large");
    return;
  }
  w.finalize();
  resp.statusCode = 200;
  resp.contentType = "application/json; charset=utf-8";
  resp.noStore = true;
  resp.bodyLen = w.len;
}

THINGSLINK_WIFI_NOINLINE void ThingsLinkWiFiManager::handleApiProvisioning(
    PortalHttpResponse& resp) noexcept {
  resp.clear();
  const std::string_view devKey =
      (mqttClient_ != nullptr) ? mqttClient_->getDeviceKey() : std::string_view{};
  const std::string_view projCode =
      (mqttClient_ != nullptr) ? mqttClient_->getProjectCode() : std::string_view{};
  const bool wifiConn = (platform_ != nullptr) && platform_->isStaConnected();

  JsonBufWriter w(resp.body, kMaxPortalResponseBodyBytes);
  w.appendChar('{');
  w.appendFieldStr("provisioning_mode", provisioningModeName(), true);
  w.appendFieldStr("device_key", devKey);
  w.appendFieldStr("project_code", projCode);
  w.appendFieldBool("portal_active", portalActive_);
  w.appendFieldStr("ap_ssid", apSsid_);
  w.appendFieldBool("wifi_configured", hasSavedCredentials_);
  w.appendFieldBool("wifi_connected", wifiConn);
  w.appendChar('}');
  if (w.failed) {
    setJsonErrorResponse(resp, 500, "response_too_large");
    return;
  }
  w.finalize();
  resp.statusCode = 200;
  resp.contentType = "application/json; charset=utf-8";
  resp.noStore = true;
  resp.bodyLen = w.len;
}

THINGSLINK_WIFI_NOINLINE void ThingsLinkWiFiManager::handleApiWifiList(
    PortalHttpResponse& resp) noexcept {
  resp.clear();
  std::size_t rawCount = 0;
  if (platform_ != nullptr) {
    rawCount = platform_->scanNetworks(scanBuf_, kMaxWifiScanEntries);
    if (rawCount > kMaxWifiScanEntries) {
      rawCount = kMaxWifiScanEntries;
    }
  }

  // Deduplicate by exact SSID keeping highest RSSI, and filter empty or weak entries.
  std::size_t uniqueCount = 0;
  for (std::size_t i = 0; i < rawCount; ++i) {
    const WifiScanEntry& cand = scanBuf_[i];
    const std::size_t sLen =
        (cand.ssidLen <= kMaxWifiSsidBytes) ? cand.ssidLen : boundedStrLen(cand.ssid, kMaxWifiSsidBytes);
    const std::string_view candSsid(cand.ssid, sLen);
    if (candSsid.empty() || !isValidUtf8(candSsid)) {
      continue;
    }
    if (rssiToSignalQuality(cand.rssi) < minSignalQuality_) {
      continue;
    }
    bool merged = false;
    for (std::size_t j = 0; j < uniqueCount; ++j) {
      const std::string_view existSsid(scanBuf_[j].ssid, scanBuf_[j].ssidLen);
      if (existSsid == candSsid) {
        if (cand.rssi > scanBuf_[j].rssi) {
          scanBuf_[j] = cand;
          scanBuf_[j].ssidLen = sLen;
          scanBuf_[j].ssid[sLen] = '\0';
        }
        merged = true;
        break;
      }
    }
    if (!merged) {
      if (uniqueCount != i) {
        scanBuf_[uniqueCount] = cand;
      }
      scanBuf_[uniqueCount].ssidLen = sLen;
      scanBuf_[uniqueCount].ssid[sLen] = '\0';
      ++uniqueCount;
    }
  }

  // Sort descending by RSSI (lexicographic SSID tie-breaker), in-place without recursion or heap.
  for (std::size_t i = 1; i < uniqueCount; ++i) {
    std::size_t j = i;
    while (j > 0) {
      const WifiScanEntry& prev = scanBuf_[j - 1];
      const WifiScanEntry& curr = scanBuf_[j];
      const bool shouldSwap =
          (curr.rssi > prev.rssi) ||
          (curr.rssi == prev.rssi &&
           std::string_view(curr.ssid, curr.ssidLen) < std::string_view(prev.ssid, prev.ssidLen));
      if (!shouldSwap) {
        break;
      }
      const WifiScanEntry tmp = prev;
      scanBuf_[j - 1] = curr;
      scanBuf_[j] = tmp;
      --j;
    }
  }

  JsonBufWriter w(resp.body, kMaxPortalResponseBodyBytes);
  w.appendChar('[');
  for (std::size_t i = 0; i < uniqueCount; ++i) {
    const std::size_t checkpoint = w.len;
    if (i > 0U) {
      w.appendChar(',');
    }
    w.appendChar('{');
    w.appendFieldStr("ssid", std::string_view(scanBuf_[i].ssid, scanBuf_[i].ssidLen), true);
    w.appendFieldI64("rssi", scanBuf_[i].rssi);
    w.appendFieldI64("quality", rssiToSignalQuality(scanBuf_[i].rssi));
    w.appendFieldStr("auth", scanBuf_[i].auth[0] != '\0' ? std::string_view(scanBuf_[i].auth)
                                                         : std::string_view("UNKNOWN"));
    w.appendChar('}');
    if (w.failed || w.len >= kMaxPortalResponseBodyBytes) {
      // Roll back partial item cleanly so response remains valid JSON.
      w.len = checkpoint;
      w.failed = false;
      break;
    }
  }
  w.appendChar(']');
  w.finalize();
  resp.statusCode = 200;
  resp.contentType = "application/json; charset=utf-8";
  resp.noStore = true;
  resp.bodyLen = w.len;
}

THINGSLINK_WIFI_NOINLINE void ThingsLinkWiFiManager::handleApiWifiSave(
    const PortalHttpRequest& req,
    PortalHttpResponse& resp) noexcept {
  resp.clear();
  scratchWifi_.clear();

  if (req.rawBodyBytes > kMaxPortalRequestBodyBytes || req.body.size() > kMaxPortalRequestBodyBytes) {
    setJsonErrorResponse(resp, 413, "payload_too_large");
    return;
  }
  if (validateJson(req.body) != Error::Ok) {
    setJsonErrorResponse(resp, 400, "invalid_json");
    return;
  }

  std::size_t pos = 0;
  skipJsonWs(req.body, pos);
  if (pos >= req.body.size() || req.body[pos] != '{') {
    setJsonErrorResponse(resp, 400, "invalid_json");
    return;
  }
  ++pos;
  skipJsonWs(req.body, pos);

  bool hasSsid = false;
  bool connectAfter = true;

  if (pos < req.body.size() && req.body[pos] != '}') {
    for (;;) {
      skipJsonWs(req.body, pos);
      const std::size_t keyStart = pos;
      if (!skipValidatedString(req.body, pos)) {
        scratchWifi_.clear();
        setJsonErrorResponse(resp, 400, "invalid_json");
        return;
      }
      const std::string_view rawKey = req.body.substr(keyStart, pos - keyStart);
      char decodedKey[32]{};
      std::size_t keyLen = 0;
      if (!decodeValidatedJsonString(rawKey, decodedKey, sizeof(decodedKey), keyLen)) {
        scratchWifi_.clear();
        setJsonErrorResponse(resp, 400, "unknown_field");
        return;
      }
      const std::string_view keyView(decodedKey, keyLen);

      skipJsonWs(req.body, pos);
      if (pos >= req.body.size() || req.body[pos] != ':') {
        scratchWifi_.clear();
        setJsonErrorResponse(resp, 400, "invalid_json");
        return;
      }
      ++pos;
      skipJsonWs(req.body, pos);
      const std::size_t valStart = pos;
      if (!skipValidatedValue(req.body, pos)) {
        scratchWifi_.clear();
        setJsonErrorResponse(resp, 400, "invalid_json");
        return;
      }
      const std::string_view valSlice = req.body.substr(valStart, pos - valStart);

      if (keyView == "ssid") {
        std::size_t ssidLen = 0;
        if (valSlice.empty() || valSlice.front() != '"' ||
            !decodeValidatedJsonString(valSlice, scratchWifi_.ssid, sizeof(scratchWifi_.ssid), ssidLen) ||
            !isValidWifiSsid(std::string_view(scratchWifi_.ssid, ssidLen))) {
          scratchWifi_.clear();
          setJsonErrorResponse(resp, 400, "invalid_ssid");
          return;
        }
        hasSsid = true;
      } else if (keyView == "password") {
        std::size_t passLen = 0;
        if (valSlice.empty() || valSlice.front() != '"' ||
            !decodeValidatedJsonString(valSlice, scratchWifi_.password,
                                       sizeof(scratchWifi_.password), passLen) ||
            !isValidWifiPassword(std::string_view(scratchWifi_.password, passLen))) {
          scratchWifi_.clear();
          setJsonErrorResponse(resp, 400, "invalid_password");
          return;
        }
      } else if (keyView == "connect") {
        if (valSlice == "true") {
          connectAfter = true;
        } else if (valSlice == "false") {
          connectAfter = false;
        } else {
          scratchWifi_.clear();
          setJsonErrorResponse(resp, 400, "invalid_connect_flag");
          return;
        }
      } else {
        scratchWifi_.clear();
        setJsonErrorResponse(resp, 400, "unknown_field");
        return;
      }

      skipJsonWs(req.body, pos);
      if (pos < req.body.size() && req.body[pos] == ',') {
        ++pos;
        continue;
      }
      if (pos < req.body.size() && req.body[pos] == '}') {
        break;
      }
      scratchWifi_.clear();
      setJsonErrorResponse(resp, 400, "invalid_json");
      return;
    }
  }

  if (!hasSsid) {
    scratchWifi_.clear();
    setJsonErrorResponse(resp, 400, "invalid_ssid");
    return;
  }

  if (storage_ == nullptr || ThingsLinkWifiStorage::save(*storage_, scratchWifi_) != Error::Ok) {
    scratchWifi_.clear();
    lastError_ = Error::StorageFailed;
    logDebug(LogLevel::Error, "wifi-mgr: failed to persist wifi credentials");
    setJsonErrorResponse(resp, 500, "storage_failed");
    return;
  }

  savedWifi_ = scratchWifi_;
  scratchWifi_.clear();
  hasSavedCredentials_ = true;
  lastError_ = Error::Ok;
  portalCloseScheduled_ = false;
  pendingPortalClose_ = false;
  saveConfigNotified_ = false;
  portalCloseAtMs_ = 0ULL;
  if (platform_ != nullptr) {
    // Refresh portal inactivity timeout on user save interaction.
    portalStartedMs_ = platform_->monotonicMs();
  }

  const char* statusText = "saved";
  if (connectAfter && platform_ != nullptr) {
    portalConnectPending_ = true;
    portalStaStatus_ = PortalStaStatus::Connecting;
    portalConnectStartMs_ = portalStartedMs_;
    platform_->disconnectSta();
    platform_->startStaConnect(savedWifi_.ssid, savedWifi_.password);
    statusText = "connecting";
    logDebug(LogLevel::Info, "wifi-mgr: credentials saved, connecting STA");
  } else {
    portalConnectPending_ = false;
    portalStaStatus_ = PortalStaStatus::Idle;
    if (breakAfterConfig_) {
      pendingPortalClose_ = true;
    }
    logDebug(LogLevel::Info, "wifi-mgr: credentials saved");
  }

  JsonBufWriter w(resp.body, kMaxPortalResponseBodyBytes);
  w.appendRaw("{\"ok\":true,\"status\":");
  w.appendEscaped(statusText);
  w.appendChar('}');
  w.finalize();
  resp.statusCode = 200;
  resp.contentType = "application/json; charset=utf-8";
  resp.noStore = true;
  resp.bodyLen = w.len;
}

THINGSLINK_WIFI_NOINLINE void ThingsLinkWiFiManager::handleApiWifiStatus(
    PortalHttpResponse& resp) noexcept {
  resp.clear();
  diagBuf_.clear();
  if (platform_ != nullptr) {
    platform_->getDiagnostics(diagBuf_);
  }
  const bool wifiConn = (platform_ != nullptr) && platform_->isStaConnected();
  const std::string_view staSsid =
      (diagBuf_.staSsid[0] != '\0') ? std::string_view(diagBuf_.staSsid)
                                    : std::string_view(savedWifi_.ssid);

  JsonBufWriter w(resp.body, kMaxPortalResponseBodyBytes);
  w.appendChar('{');
  w.appendFieldStr("status", staStatusName(), true);
  w.appendFieldBool("wifi_connected", wifiConn);
  w.appendFieldStr("sta_ssid", staSsid);
  w.appendFieldStr("local_ip", diagBuf_.localIp);
  w.appendFieldI64("rssi", diagBuf_.rssi);
  w.appendFieldU64("last_err", static_cast<std::uint64_t>(lastError_));
  w.appendFieldBool("portal_active", portalActive_);
  w.appendChar('}');
  if (w.failed) {
    setJsonErrorResponse(resp, 500, "response_too_large");
    return;
  }
  w.finalize();
  resp.statusCode = 200;
  resp.contentType = "application/json; charset=utf-8";
  resp.noStore = true;
  resp.bodyLen = w.len;
}

THINGSLINK_WIFI_NOINLINE void ThingsLinkWiFiManager::handleApiReset(
    PortalHttpResponse& resp) noexcept {
  resp.clear();
  const Error err = resetSettingsInternal(false);
  if (err != Error::Ok) {
    setJsonErrorResponse(resp, 500, "storage_failed");
    return;
  }
  JsonBufWriter w(resp.body, kMaxPortalResponseBodyBytes);
  w.appendRaw("{\"ok\":true}");
  w.finalize();
  resp.statusCode = 200;
  resp.contentType = "application/json; charset=utf-8";
  resp.noStore = true;
  resp.bodyLen = w.len;
}

void ThingsLinkWiFiManager::handleHttpRequest(const PortalHttpRequest& req,
                                              PortalHttpResponse& resp) noexcept {
  resp.clear();
  // Strip any query string from path before matching.
  std::string_view path = req.path;
  const std::size_t qPos = path.find('?');
  if (qPos != std::string_view::npos) {
    path = path.substr(0, qPos);
  }

  if (path == "/" || path == "/index.html") {
    if (req.method != PortalHttpMethod::Get) {
      setJsonErrorResponse(resp, 405, "method_not_allowed");
      return;
    }
    resp.statusCode = 200;
    resp.contentType = "text/html; charset=utf-8";
    resp.noStore = true;
    resp.staticBody = kCaptivePortalHtml;
    resp.staticBodyLen = sizeof(kCaptivePortalHtml) - 1U;
    return;
  }

  if (isCaptiveProbePath(path)) {
    if (req.method != PortalHttpMethod::Get) {
      setJsonErrorResponse(resp, 405, "method_not_allowed");
      return;
    }
    handleCaptiveProbe(resp);
    return;
  }

  if (path == "/api/info") {
    if (req.method != PortalHttpMethod::Get) {
      setJsonErrorResponse(resp, 405, "method_not_allowed");
      return;
    }
    handleApiInfo(resp);
    return;
  }

  if (path == "/api/provisioning") {
    if (req.method != PortalHttpMethod::Get) {
      setJsonErrorResponse(resp, 405, "method_not_allowed");
      return;
    }
    handleApiProvisioning(resp);
    return;
  }

  if (path == "/api/wifilist") {
    if (req.method != PortalHttpMethod::Get) {
      setJsonErrorResponse(resp, 405, "method_not_allowed");
      return;
    }
    handleApiWifiList(resp);
    return;
  }

  if (path == "/api/wifisave") {
    if (req.method != PortalHttpMethod::Post) {
      setJsonErrorResponse(resp, 405, "method_not_allowed");
      return;
    }
    handleApiWifiSave(req, resp);
    return;
  }

  if (path == "/api/wifistatus") {
    if (req.method != PortalHttpMethod::Get) {
      setJsonErrorResponse(resp, 405, "method_not_allowed");
      return;
    }
    handleApiWifiStatus(resp);
    return;
  }

  if (path == "/api/reset") {
    if (req.method != PortalHttpMethod::Post) {
      setJsonErrorResponse(resp, 405, "method_not_allowed");
      return;
    }
    handleApiReset(resp);
    return;
  }

  setJsonErrorResponse(resp, 404, "not_found");
}

}  // namespace thingslink::esp
