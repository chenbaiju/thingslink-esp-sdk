#include "ThingsLinkCertClient.h"

#include "ThingsLinkProtocol.h"

#include <cstdio>
#include <cstring>
#include <limits>

#if defined(ARDUINO_ARCH_ESP32)
#include <esp_http_client.h>
#include <esp_tls.h>
#include <mbedtls/x509.h>
#if __has_include(<esp_crt_bundle.h>)
#include <esp_crt_bundle.h>
#define THINGSLINK_HTTP_HAS_ESP_CRT_BUNDLE 1
#else
#define THINGSLINK_HTTP_HAS_ESP_CRT_BUNDLE 0
#endif
#endif

#if defined(__GNUC__) || defined(__clang__)
#define THINGSLINK_CERT_NOINLINE __attribute__((noinline))
#else
#define THINGSLINK_CERT_NOINLINE
#endif

namespace thingslink::esp {
namespace {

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
  if (pos + 4 > sv.size()) {
    return false;
  }
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const int d = hexVal(sv[pos + i]);
    if (d < 0) {
      return false;
    }
    v = (v << 4) | static_cast<std::uint32_t>(d);
  }
  out = v;
  return true;
}

bool nextValidatedCodepoint(std::string_view content,
                            std::size_t& cursor,
                            std::uint32_t& outCp) noexcept {
  if (cursor >= content.size()) {
    return false;
  }
  const unsigned char c = static_cast<unsigned char>(content[cursor]);
  if (c == '\\') {
    ++cursor;
    if (cursor >= content.size()) {
      return false;
    }
    const char esc = content[cursor++];
    switch (esc) {
      case '"':
        outCp = '"';
        return true;
      case '\\':
        outCp = '\\';
        return true;
      case '/':
        outCp = '/';
        return true;
      case 'b':
        outCp = 0x08U;
        return true;
      case 'f':
        outCp = 0x0CU;
        return true;
      case 'n':
        outCp = 0x0AU;
        return true;
      case 'r':
        outCp = 0x0DU;
        return true;
      case 't':
        outCp = 0x09U;
        return true;
      case 'u': {
        std::uint32_t u1 = 0;
        if (!parseHex4(content, cursor, u1)) {
          return false;
        }
        cursor += 4;
        if (u1 >= 0xD800U && u1 <= 0xDBFFU) {
          if (cursor + 6 > content.size() || content[cursor] != '\\' ||
              content[cursor + 1] != 'u') {
            return false;
          }
          cursor += 2;
          std::uint32_t u2 = 0;
          if (!parseHex4(content, cursor, u2) || u2 < 0xDC00U || u2 > 0xDFFFU) {
            return false;
          }
          cursor += 4;
          outCp = 0x10000U + ((u1 - 0xD800U) << 10) + (u2 - 0xDC00U);
          return true;
        }
        outCp = u1;
        return true;
      }
      default:
        return false;
    }
  }
  if (c < 0x80U) {
    ++cursor;
    outCp = c;
    return true;
  }
  std::size_t extra = 0;
  std::uint32_t cp = 0;
  if (c >= 0xC2U && c <= 0xDFU) {
    extra = 1;
    cp = c & 0x1FU;
  } else if (c >= 0xE0U && c <= 0xEFU) {
    extra = 2;
    cp = c & 0x0FU;
  } else if (c >= 0xF0U && c <= 0xF4U) {
    extra = 3;
    cp = c & 0x07U;
  } else {
    return false;
  }
  if (cursor + 1 + extra > content.size()) {
    return false;
  }
  ++cursor;
  for (std::size_t i = 0; i < extra; ++i) {
    const unsigned char d = static_cast<unsigned char>(content[cursor++]);
    cp = (cp << 6) | (d & 0x3FU);
  }
  outCp = cp;
  return true;
}

bool encodeUtf8Cp(std::uint32_t cp, char* out, std::size_t outCap, std::size_t& outLen) noexcept {
  if (cp <= 0x7FU) {
    if (outLen + 1 > outCap) {
      return false;
    }
    out[outLen++] = static_cast<char>(cp);
    return true;
  }
  if (cp <= 0x7FFU) {
    if (outLen + 2 > outCap) {
      return false;
    }
    out[outLen++] = static_cast<char>(0xC0U | (cp >> 6));
    out[outLen++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  if (cp <= 0xFFFFU) {
    if (outLen + 3 > outCap) {
      return false;
    }
    out[outLen++] = static_cast<char>(0xE0U | (cp >> 12));
    out[outLen++] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
    out[outLen++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  if (cp <= 0x10FFFFU) {
    if (outLen + 4 > outCap) {
      return false;
    }
    out[outLen++] = static_cast<char>(0xF0U | (cp >> 18));
    out[outLen++] = static_cast<char>(0x80U | ((cp >> 12) & 0x3FU));
    out[outLen++] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
    out[outLen++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  return false;
}

bool scanValidatedString(std::string_view sv,
                         std::size_t& pos,
                         std::string_view& outContent) noexcept {
  if (pos >= sv.size() || sv[pos] != '"') {
    return false;
  }
  ++pos;
  const std::size_t start = pos;
  while (pos < sv.size()) {
    const char c = sv[pos++];
    if (c == '\\') {
      if (pos >= sv.size()) {
        return false;
      }
      ++pos;
    } else if (c == '"') {
      outContent = sv.substr(start, (pos - 1) - start);
      return true;
    }
  }
  return false;
}

bool skipValidatedValue(std::string_view sv, std::size_t& pos) noexcept {
  if (pos >= sv.size()) {
    return false;
  }
  const char c = sv[pos];
  if (c == '"') {
    std::string_view unused;
    return scanValidatedString(sv, pos, unused);
  }
  if (c == '{' || c == '[') {
    std::size_t depth = 0;
    bool inStr = false;
    while (pos < sv.size()) {
      const char ch = sv[pos++];
      if (inStr) {
        if (ch == '\\') {
          if (pos >= sv.size()) {
            return false;
          }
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
          if (depth == 0) {
            return false;
          }
          --depth;
          if (depth == 0) {
            return true;
          }
        }
      }
    }
    return false;
  }
  while (pos < sv.size()) {
    const char ch = sv[pos];
    if (isJsonWs(ch) || ch == ',' || ch == '}' || ch == ']') {
      return true;
    }
    ++pos;
  }
  return true;
}

bool validatedKeyEqualsAscii(std::string_view rawContent, std::string_view target) noexcept {
  std::size_t cursor = 0;
  std::size_t idx = 0;
  while (cursor < rawContent.size() && idx < target.size()) {
    std::uint32_t cp = 0;
    if (!nextValidatedCodepoint(rawContent, cursor, cp)) {
      return false;
    }
    if (cp != static_cast<unsigned char>(target[idx++])) {
      return false;
    }
  }
  return cursor == rawContent.size() && idx == target.size();
}

// Finds a top-level member inside an already-validated JSON object string.
bool findValidatedObjectMember(std::string_view objJson,
                               std::string_view targetKey,
                               std::string_view& outValueSlice) noexcept {
  outValueSlice = {};
  std::size_t pos = 0;
  skipJsonWs(objJson, pos);
  if (pos >= objJson.size() || objJson[pos] != '{') {
    return false;
  }
  ++pos;
  skipJsonWs(objJson, pos);
  if (pos < objJson.size() && objJson[pos] == '}') {
    return false;
  }

  while (pos < objJson.size()) {
    skipJsonWs(objJson, pos);
    std::string_view rawKey;
    if (!scanValidatedString(objJson, pos, rawKey)) {
      return false;
    }
    skipJsonWs(objJson, pos);
    if (pos >= objJson.size() || objJson[pos] != ':') {
      return false;
    }
    ++pos;
    skipJsonWs(objJson, pos);
    const std::size_t valStart = pos;
    if (!skipValidatedValue(objJson, pos)) {
      return false;
    }
    const std::size_t valEnd = pos;
    if (validatedKeyEqualsAscii(rawKey, targetKey)) {
      outValueSlice = objJson.substr(valStart, valEnd - valStart);
      return true;
    }
    skipJsonWs(objJson, pos);
    if (pos >= objJson.size() || objJson[pos] == '}') {
      return false;
    }
    if (objJson[pos] != ',') {
      return false;
    }
    ++pos;
  }
  return false;
}

bool decodeValidatedJsonString(std::string_view quotedSlice,
                               char* outBuf,
                               std::size_t outCap,
                               std::size_t& outLen) noexcept {
  outLen = 0;
  if (outBuf == nullptr || outCap == 0U) {
    return false;
  }
  outBuf[0] = '\0';
  std::size_t pos = 0;
  std::string_view content;
  if (!scanValidatedString(quotedSlice, pos, content) || pos != quotedSlice.size()) {
    return false;
  }
  std::size_t cursor = 0;
  while (cursor < content.size()) {
    std::uint32_t cp = 0;
    if (!nextValidatedCodepoint(content, cursor, cp)) {
      outBuf[0] = '\0';
      outLen = 0;
      return false;
    }
    if (!encodeUtf8Cp(cp, outBuf, outCap - 1, outLen)) {
      outBuf[0] = '\0';
      outLen = 0;
      return false;
    }
  }
  outBuf[outLen] = '\0';
  return true;
}

bool parseValidatedJsonInt(std::string_view token, int& outVal) noexcept {
  outVal = 0;
  if (token.empty()) {
    return false;
  }
  std::size_t pos = 0;
  bool negative = false;
  if (token[pos] == '-') {
    negative = true;
    ++pos;
  }
  if (pos >= token.size()) {
    return false;
  }
  std::uint64_t mag = 0;
  while (pos < token.size()) {
    const char c = token[pos++];
    if (c < '0' || c > '9') {
      return false;
    }
    mag = mag * 10ULL + static_cast<std::uint64_t>(c - '0');
    if (mag > 2147483648ULL) {
      return false;
    }
  }
  if (negative) {
    if (mag > 2147483648ULL) {
      return false;
    }
    outVal = (mag == 2147483648ULL) ? (-2147483647 - 1) : -static_cast<int>(mag);
  } else {
    if (mag > 2147483647ULL) {
      return false;
    }
    outVal = static_cast<int>(mag);
  }
  return true;
}

bool isValidatedJsonObject(std::string_view body) noexcept {
  std::size_t pos = 0;
  skipJsonWs(body, pos);
  return pos < body.size() && body[pos] == '{';
}

Error classifyHttpFailureStatus(int httpStatus) noexcept {
  if (httpStatus == 429) {
    return Error::RateLimited;
  }
  if (httpStatus == 409) {
    return Error::Conflict;
  }
  if (httpStatus == 401 || httpStatus == 403) {
    return Error::AuthRejected;
  }
  if (httpStatus >= 400 && httpStatus < 500) {
    return Error::InvalidArgument;
  }
  if (httpStatus >= 500 && httpStatus < 600) {
    return Error::TransportFailed;
  }
  if (httpStatus <= 0) {
    return Error::TransportFailed;
  }
  return Error::InvalidMessage;
}

int tryExtractBackendErrorCode(std::string_view body) noexcept {
  if (body.empty() || body.size() > kMaxHttpResponseBytes || validateJson(body) != Error::Ok ||
      !isValidatedJsonObject(body)) {
    return 0;
  }
  std::string_view slice;
  int code = 0;
  if (findValidatedObjectMember(body, "errcode", slice) && parseValidatedJsonInt(slice, code)) {
    return code;
  }
  if (findValidatedObjectMember(body, "code", slice) && parseValidatedJsonInt(slice, code)) {
    return code;
  }
  return 0;
}

struct JsonBodyBuilder {
  char* buf{nullptr};
  std::size_t cap{0};
  std::size_t len{0};
  bool failed{false};

  JsonBodyBuilder(char* data, std::size_t maxLen) noexcept
      : buf(data), cap(maxLen), len(0), failed(false) {}

  void appendRaw(std::string_view sv) noexcept {
    if (failed || buf == nullptr || sv.size() > cap - len) {
      failed = true;
      return;
    }
    if (!sv.empty()) {
      std::memcpy(buf + len, sv.data(), sv.size());
      len += sv.size();
    }
  }

  void appendEscaped(std::string_view sv) noexcept {
    if (failed || buf == nullptr || len >= cap) {
      failed = true;
      return;
    }
    std::size_t written = 0;
    if (escapeJsonString(sv, buf + len, (cap - len) + 1U, &written) != Error::Ok) {
      failed = true;
      return;
    }
    len += written;
  }

  void finalize() noexcept {
    if (buf != nullptr && !failed) {
      buf[len] = '\0';
    }
  }
};

Error parseHttpUrlViews(std::string_view url,
                        bool allowPlaintextHttp,
                        std::size_t maxUrlBytes,
                        bool& outUseTls,
                        std::uint16_t& outPort,
                        std::string_view& outHost,
                        std::string_view& outPath) noexcept {
  outUseTls = true;
  outPort = 443U;
  outHost = std::string_view{};
  outPath = std::string_view{};

  if (url.empty() || url.size() > maxUrlBytes) {
    return Error::InvalidArgument;
  }
  for (char ch : url) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c <= 0x20U || c >= 0x7FU || ch == '?' || ch == '#' || ch == '@' || ch == '\\') {
      return Error::InvalidArgument;
    }
  }

  bool useTls = true;
  std::uint16_t defaultPort = 443U;
  std::string_view rest;
  if (url.size() > 8U && url.substr(0, 8) == "https://") {
    useTls = true;
    defaultPort = 443U;
    rest = url.substr(8);
  } else if (url.size() > 7U && url.substr(0, 7) == "http://") {
    if (!allowPlaintextHttp) {
      return Error::TlsFailed;
    }
    useTls = false;
    defaultPort = 80U;
    rest = url.substr(7);
  } else {
    return Error::InvalidArgument;
  }

  const std::size_t slashPos = rest.find('/');
  const std::string_view authority =
      (slashPos == std::string_view::npos) ? rest : rest.substr(0, slashPos);
  std::string_view path =
      (slashPos == std::string_view::npos) ? std::string_view{} : rest.substr(slashPos);

  if (authority.empty()) {
    return Error::InvalidArgument;
  }

  std::string_view host = authority;
  std::uint16_t port = defaultPort;
  const std::size_t colonPos = authority.find(':');
  if (colonPos != std::string_view::npos) {
    host = authority.substr(0, colonPos);
    const std::string_view portStr = authority.substr(colonPos + 1);
    if (portStr.empty() || portStr.size() > 5U || portStr.front() == '0') {
      return Error::InvalidArgument;
    }
    std::uint32_t portVal = 0;
    for (char ch : portStr) {
      if (ch < '0' || ch > '9') {
        return Error::InvalidArgument;
      }
      portVal = portVal * 10U + static_cast<std::uint32_t>(ch - '0');
    }
    if (portVal == 0U || portVal > 65535U) {
      return Error::InvalidArgument;
    }
    port = static_cast<std::uint16_t>(portVal);
  }

  if (host.empty() || host.size() > kMaxHostBytes || host.find(':') != std::string_view::npos) {
    return Error::InvalidArgument;
  }

  while (!path.empty() && path.back() == '/') {
    path.remove_suffix(1);
  }
  if (!path.empty()) {
    if (path.front() != '/' || path.find("//") != std::string_view::npos) {
      return Error::InvalidArgument;
    }
  }
  if (path.size() > kMaxHttpPathBytes) {
    return Error::TooLarge;
  }

  outUseTls = useTls;
  outPort = port;
  outHost = host;
  outPath = path;
  return Error::Ok;
}

Error parseHttpUrlBounded(std::string_view url,
                          bool allowPlaintextHttp,
                          std::size_t maxUrlBytes,
                          ParsedHttpEndpoint& out) noexcept {
  out.clear();
  bool useTls = true;
  std::uint16_t port = 443U;
  std::string_view host;
  std::string_view path;
  const Error err = parseHttpUrlViews(url, allowPlaintextHttp, maxUrlBytes,
                                      useTls, port, host, path);
  if (err != Error::Ok) {
    return err;
  }
  out.useTls = useTls;
  out.port = port;
  std::memcpy(out.host, host.data(), host.size());
  out.host[host.size()] = '\0';
  if (!path.empty()) {
    std::memcpy(out.basePath, path.data(), path.size());
  }
  out.basePath[path.size()] = '\0';
  return Error::Ok;
}

THINGSLINK_CERT_NOINLINE Error buildEndpointUrl(std::string_view apiBaseUrl,
                                                std::string_view routePath,
                                                bool allowPlaintextHttp,
                                                char* outUrl,
                                                std::size_t outUrlCap,
                                                bool& outUseTls) noexcept {
  outUseTls = true;
  if (outUrl != nullptr && outUrlCap > 0U) {
    outUrl[0] = '\0';
  }
  bool useTls = true;
  std::uint16_t port = 443U;
  std::string_view host;
  std::string_view basePath;
  const Error err = parseHttpUrlViews(apiBaseUrl, allowPlaintextHttp, kMaxEndpointUrlBytes,
                                      useTls, port, host, basePath);
  if (err != Error::Ok) {
    return err;
  }
  outUseTls = useTls;

  JsonBodyBuilder w(outUrl, (outUrlCap > 0U) ? (outUrlCap - 1U) : 0U);
  w.appendRaw(useTls ? "https://" : "http://");
  w.appendRaw(host);
  const bool defaultPort = (useTls && port == 443U) || (!useTls && port == 80U);
  if (!defaultPort) {
    w.appendRaw(":");
    char portDigits[6]{};
    std::size_t count = 0;
    std::uint16_t p = port;
    do {
      portDigits[count++] = static_cast<char>('0' + (p % 10U));
      p = static_cast<std::uint16_t>(p / 10U);
    } while (p > 0U);
    while (count > 0U) {
      const char ch = portDigits[--count];
      w.appendRaw(std::string_view(&ch, 1));
    }
  }
  w.appendRaw(basePath);
  w.appendRaw(routePath);
  if (w.failed) {
    if (outUrl != nullptr && outUrlCap > 0U) {
      outUrl[0] = '\0';
    }
    return Error::BufferTooSmall;
  }
  w.finalize();
  return Error::Ok;
}

THINGSLINK_CERT_NOINLINE Error validateProjectKeyOnly(std::string_view projectKey) noexcept {
  char parsedProj[65]{};
  return parseProjectKey(projectKey, parsedProj, sizeof(parsedProj));
}

}  // namespace

bool isValidProductSecret(std::string_view sv) noexcept {
  if (sv.size() < kMinProductSecretBytes || sv.size() > kMaxProductSecretBytes ||
      !isValidUtf8(sv)) {
    return false;
  }
  for (char ch : sv) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20U || c == 0x7FU) {
      return false;
    }
  }
  return true;
}

Error parseApiBaseUrl(std::string_view url,
                      bool allowPlaintextHttp,
                      ParsedHttpEndpoint& out) noexcept {
  return parseHttpUrlBounded(url, allowPlaintextHttp, kMaxEndpointUrlBytes, out);
}

Error buildCertificateRequest(std::string_view apiBaseUrl,
                              std::string_view projectKey,
                              std::string_view deviceKey,
                              std::string_view typeKey,
                              std::string_view productIdentifier,
                              bool allowPlaintextHttp,
                              HttpPostRequest& outReq) noexcept {
  outReq.clear();
  auto fail = [&](Error err) noexcept -> Error {
    outReq.clear();
    return err;
  };

  if (validateProjectKeyOnly(projectKey) != Error::Ok) {
    return fail(Error::InvalidCredentials);
  }
  if (!isValidIdentifier(deviceKey)) {
    return fail(Error::InvalidIdentity);
  }
  if (!typeKey.empty() && !productIdentifier.empty()) {
    return fail(Error::InvalidArgument);
  }
  if (!typeKey.empty() && !isValidIdentifier(typeKey)) {
    return fail(Error::InvalidArgument);
  }
  if (!productIdentifier.empty() && !isValidProductIdentifier(productIdentifier)) {
    return fail(Error::InvalidArgument);
  }

  const Error urlErr = buildEndpointUrl(apiBaseUrl, "/device/v1/certificate",
                                        allowPlaintextHttp, outReq.url,
                                        sizeof(outReq.url), outReq.useTls);
  if (urlErr != Error::Ok) {
    return fail(urlErr);
  }

  std::memcpy(outReq.projectKeyHeader, projectKey.data(), projectKey.size());
  outReq.projectKeyHeader[projectKey.size()] = '\0';

  JsonBodyBuilder w(outReq.body, HttpPostRequest::kMaxRequestBodyBytes);
  w.appendRaw("{\"device_key\":\"");
  w.appendRaw(deviceKey);
  w.appendRaw("\"");
  if (!typeKey.empty()) {
    w.appendRaw(",\"type_key\":\"");
    w.appendRaw(typeKey);
    w.appendRaw("\"");
  } else if (!productIdentifier.empty()) {
    w.appendRaw(",\"product_identifier\":\"");
    w.appendRaw(productIdentifier);
    w.appendRaw("\"");
  }
  w.appendRaw("}");
  if (w.failed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  outReq.bodyLen = w.len;
  return Error::Ok;
}

Error buildProductRegisterRequest(std::string_view apiBaseUrl,
                                  std::string_view projectCode,
                                  std::string_view productKey,
                                  std::string_view productSecret,
                                  std::string_view deviceKey,
                                  bool allowPlaintextHttp,
                                  HttpPostRequest& outReq) noexcept {
  outReq.clear();
  auto fail = [&](Error err) noexcept -> Error {
    outReq.clear();
    return err;
  };

  if (!isValidIdentifier(projectCode) || !isValidIdentifier(deviceKey)) {
    return fail(Error::InvalidIdentity);
  }
  if (!isValidIdentifier(productKey)) {
    return fail(Error::InvalidArgument);
  }
  if (!isValidProductSecret(productSecret)) {
    return fail(Error::InvalidCredentials);
  }

  const Error urlErr = buildEndpointUrl(apiBaseUrl, "/api/v1/emqx/register",
                                        allowPlaintextHttp, outReq.url,
                                        sizeof(outReq.url), outReq.useTls);
  if (urlErr != Error::Ok) {
    return fail(urlErr);
  }

  JsonBodyBuilder w(outReq.body, HttpPostRequest::kMaxRequestBodyBytes);
  w.appendRaw("{\"projectKey\":\"");
  w.appendRaw(projectCode);
  w.appendRaw("\",\"productKey\":\"");
  w.appendRaw(productKey);
  w.appendRaw("\",\"productSecret\":");
  w.appendEscaped(productSecret);
  w.appendRaw(",\"deviceKey\":\"");
  w.appendRaw(deviceKey);
  w.appendRaw("\"}");
  if (w.failed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  outReq.bodyLen = w.len;
  return Error::Ok;
}

Error buildProductIdentifierRegisterRequest(std::string_view apiBaseUrl,
                                            std::string_view projectCode,
                                            std::string_view productIdentifier,
                                            std::string_view productSecret,
                                            std::string_view deviceKey,
                                            bool allowPlaintextHttp,
                                            HttpPostRequest& outReq) noexcept {
  outReq.clear();
  auto fail = [&](Error err) noexcept -> Error {
    outReq.clear();
    return err;
  };

  if (!isValidIdentifier(projectCode) || !isValidIdentifier(deviceKey)) {
    return fail(Error::InvalidIdentity);
  }
  if (!isValidProductIdentifier(productIdentifier)) {
    return fail(Error::InvalidArgument);
  }
  if (!isValidProductSecret(productSecret)) {
    return fail(Error::InvalidCredentials);
  }

  const Error urlErr = buildEndpointUrl(apiBaseUrl, "/api/v1/emqx/register-by-product-identifier",
                                        allowPlaintextHttp, outReq.url,
                                        sizeof(outReq.url), outReq.useTls);
  if (urlErr != Error::Ok) {
    return fail(urlErr);
  }

  JsonBodyBuilder w(outReq.body, HttpPostRequest::kMaxRequestBodyBytes);
  w.appendRaw("{\"projectKey\":\"");
  w.appendRaw(projectCode);
  w.appendRaw("\",\"productIdentifier\":\"");
  w.appendRaw(productIdentifier);
  w.appendRaw("\",\"productSecret\":");
  w.appendEscaped(productSecret);
  w.appendRaw(",\"deviceKey\":\"");
  w.appendRaw(deviceKey);
  w.appendRaw("\"}");
  if (w.failed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  outReq.bodyLen = w.len;
  return Error::Ok;
}

Error parseCertificateResponse(int httpStatus,
                               std::string_view body,
                               bool truncated,
                               CertificateResult& out) noexcept {
  out.clear();
  auto fail = [&](Error err, int backendCode = 0) noexcept -> Error {
    out.clear();
    out.httpStatus = httpStatus;
    out.backendErrorCode = backendCode;
    return err;
  };

  if (truncated || body.size() > kMaxHttpResponseBytes) {
    return fail(Error::TooLarge);
  }
  if (httpStatus != 200) {
    const int backendCode = tryExtractBackendErrorCode(body);
    return fail(classifyHttpFailureStatus(httpStatus), backendCode);
  }

  const Error jsonErr = validateJson(body);
  if (jsonErr != Error::Ok) {
    return fail(jsonErr);
  }
  if (!isValidatedJsonObject(body)) {
    return fail(Error::InvalidJson);
  }

  std::string_view resultSlice;
  int resultCode = 0;
  if (!findValidatedObjectMember(body, "result", resultSlice) ||
      !parseValidatedJsonInt(resultSlice, resultCode)) {
    return fail(Error::InvalidMessage);
  }
  if (resultCode != 1) {
    const int backendCode = tryExtractBackendErrorCode(body);
    return fail(Error::InvalidMessage, backendCode);
  }

  std::string_view deviceSlice;
  if (!findValidatedObjectMember(body, "device", deviceSlice) ||
      !isValidatedJsonObject(deviceSlice)) {
    return fail(Error::InvalidMessage);
  }

  std::string_view tokenSlice;
  std::size_t tokenLen = 0;
  if (!findValidatedObjectMember(deviceSlice, "access_token", tokenSlice) ||
      !decodeValidatedJsonString(tokenSlice, out.accessToken, sizeof(out.accessToken), tokenLen) ||
      !isValidAccessToken(std::string_view(out.accessToken, tokenLen))) {
    return fail(Error::InvalidMessage);
  }

  std::string_view protoKeySlice;
  std::size_t protoKeyLen = 0;
  if (!findValidatedObjectMember(deviceSlice, "protocol_device_key", protoKeySlice) ||
      !decodeValidatedJsonString(protoKeySlice, out.protocolDeviceKey,
                                 sizeof(out.protocolDeviceKey), protoKeyLen) ||
      !isValidIdentifier(std::string_view(out.protocolDeviceKey, protoKeyLen))) {
    return fail(Error::InvalidMessage);
  }

  std::string_view idSlice;
  std::size_t idLen = 0;
  if (findValidatedObjectMember(deviceSlice, "id", idSlice)) {
    (void)decodeValidatedJsonString(idSlice, out.deviceId, sizeof(out.deviceId), idLen);
  }

  std::string_view nameSlice;
  std::size_t nameLen = 0;
  if (findValidatedObjectMember(deviceSlice, "name", nameSlice)) {
    (void)decodeValidatedJsonString(nameSlice, out.deviceName, sizeof(out.deviceName), nameLen);
  }

  out.httpStatus = httpStatus;
  out.backendErrorCode = 0;
  return Error::Ok;
}

Error parseRegistrationResponse(int httpStatus,
                                std::string_view body,
                                bool truncated,
                                RegistrationResult& out) noexcept {
  out.clear();
  auto fail = [&](Error err, int backendCode = 0) noexcept -> Error {
    out.clear();
    out.httpStatus = httpStatus;
    out.backendErrorCode = backendCode;
    return err;
  };

  if (truncated || body.size() > kMaxHttpResponseBytes) {
    return fail(Error::TooLarge);
  }
  // Backend strictly returns HTTP 201 Created for one-time registration; reject HTTP 200 or others.
  if (httpStatus != 201) {
    const int backendCode = tryExtractBackendErrorCode(body);
    return fail(classifyHttpFailureStatus(httpStatus), backendCode);
  }

  const Error jsonErr = validateJson(body);
  if (jsonErr != Error::Ok) {
    return fail(jsonErr);
  }
  if (!isValidatedJsonObject(body)) {
    return fail(Error::InvalidJson);
  }

  std::string_view devKeySlice;
  std::size_t devKeyLen = 0;
  if (!findValidatedObjectMember(body, "deviceKey", devKeySlice) ||
      !decodeValidatedJsonString(devKeySlice, out.deviceKey, sizeof(out.deviceKey), devKeyLen) ||
      !isValidIdentifier(std::string_view(out.deviceKey, devKeyLen))) {
    return fail(Error::InvalidMessage);
  }

  std::string_view tokSlice;
  std::size_t tokLen = 0;
  if (!findValidatedObjectMember(body, "accessToken", tokSlice) ||
      !decodeValidatedJsonString(tokSlice, out.accessToken, sizeof(out.accessToken), tokLen) ||
      !isValidAccessToken(std::string_view(out.accessToken, tokLen))) {
    return fail(Error::InvalidMessage);
  }

  std::string_view idSlice;
  std::size_t idLen = 0;
  if (findValidatedObjectMember(body, "deviceId", idSlice)) {
    (void)decodeValidatedJsonString(idSlice, out.deviceId, sizeof(out.deviceId), idLen);
  }

  out.httpStatus = httpStatus;
  out.backendErrorCode = 0;
  return Error::Ok;
}

bool isRetryableProvisioningError(Error err) noexcept {
  return err == Error::RateLimited || err == Error::TransportFailed;
}

// --- ThingsLinkCertClient ---

Error ThingsLinkCertClient::executePreparedRequest() noexcept {
  respBuf_.clear();
  if (http_ == nullptr) {
    return Error::Unsupported;
  }
  reqBuf_.caCertPem = caCertPem_;
  reqBuf_.allowInsecureSkipVerify = allowInsecureTls_;
  reqBuf_.timeoutMs = timeoutMs_;
  return http_->postJson(reqBuf_, respBuf_);
}

Error ThingsLinkCertClient::fetchProjectCertificate(std::string_view apiBaseUrl,
                                                    std::string_view projectKey,
                                                    std::string_view deviceKey,
                                                    std::string_view typeKey,
                                                    std::string_view productIdentifier,
                                                    CertificateResult& out) noexcept {
  out.clear();
  const Error buildErr = buildCertificateRequest(
      apiBaseUrl, projectKey, deviceKey, typeKey, productIdentifier, allowPlaintextHttp_, reqBuf_);
  if (buildErr != Error::Ok) {
    reqBuf_.clear();
    return buildErr;
  }
  const Error ioErr = executePreparedRequest();
  reqBuf_.clear();
  if (ioErr != Error::Ok) {
    respBuf_.clear();
    return ioErr;
  }
  const Error parseErr = parseCertificateResponse(
      respBuf_.statusCode,
      std::string_view(respBuf_.body, respBuf_.bodyLen),
      respBuf_.truncated,
      out);
  respBuf_.clear();
  return parseErr;
}

Error ThingsLinkCertClient::registerWithProductSecret(std::string_view apiBaseUrl,
                                                      std::string_view projectCode,
                                                      std::string_view productKey,
                                                      std::string_view productSecret,
                                                      std::string_view deviceKey,
                                                      RegistrationResult& out) noexcept {
  out.clear();
  const Error buildErr = buildProductRegisterRequest(
      apiBaseUrl, projectCode, productKey, productSecret, deviceKey, allowPlaintextHttp_, reqBuf_);
  if (buildErr != Error::Ok) {
    reqBuf_.clear();
    return buildErr;
  }
  const Error ioErr = executePreparedRequest();
  reqBuf_.clear();
  if (ioErr != Error::Ok) {
    respBuf_.clear();
    return ioErr;
  }
  const Error parseErr = parseRegistrationResponse(
      respBuf_.statusCode,
      std::string_view(respBuf_.body, respBuf_.bodyLen),
      respBuf_.truncated,
      out);
  respBuf_.clear();
  return parseErr;
}

Error ThingsLinkCertClient::registerByProductIdentifier(std::string_view apiBaseUrl,
                                                        std::string_view projectCode,
                                                        std::string_view productIdentifier,
                                                        std::string_view productSecret,
                                                        std::string_view deviceKey,
                                                        RegistrationResult& out) noexcept {
  out.clear();
  const Error buildErr = buildProductIdentifierRegisterRequest(
      apiBaseUrl, projectCode, productIdentifier, productSecret, deviceKey,
      allowPlaintextHttp_, reqBuf_);
  if (buildErr != Error::Ok) {
    reqBuf_.clear();
    return buildErr;
  }
  const Error ioErr = executePreparedRequest();
  reqBuf_.clear();
  if (ioErr != Error::Ok) {
    respBuf_.clear();
    return ioErr;
  }
  const Error parseErr = parseRegistrationResponse(
      respBuf_.statusCode,
      std::string_view(respBuf_.body, respBuf_.bodyLen),
      respBuf_.truncated,
      out);
  respBuf_.clear();
  return parseErr;
}

// --- Pure C++17 HTTP/1.1 Stream Transport ---

namespace {

inline char asciiLower(char c) noexcept {
  if (c >= 'A' && c <= 'Z') {
    return static_cast<char>(c - 'A' + 'a');
  }
  return c;
}

bool asciiEqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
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

bool asciiContainsTokenIgnoreCase(std::string_view haystack, std::string_view needle) noexcept {
  if (needle.empty() || needle.size() > haystack.size()) {
    return false;
  }
  for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    if (asciiEqualsIgnoreCase(haystack.substr(i, needle.size()), needle)) {
      return true;
    }
  }
  return false;
}

std::string_view trimHttpOws(std::string_view sv) noexcept {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
    sv.remove_suffix(1);
  }
  return sv;
}

bool parseUnsignedDec(std::string_view sv, std::uint64_t& out) noexcept {
  out = 0;
  if (sv.empty()) {
    return false;
  }
  for (char c : sv) {
    if (c < '0' || c > '9') {
      return false;
    }
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (out > (std::numeric_limits<std::uint64_t>::max() - digit) / 10ULL) {
      return false;
    }
    out = out * 10ULL + digit;
  }
  return true;
}

bool parseChunkSizeHex(std::string_view line, std::size_t& outSize) noexcept {
  outSize = 0;
  const std::size_t semi = line.find(';');
  std::string_view hexPart = trimHttpOws((semi != std::string_view::npos) ? line.substr(0, semi) : line);
  if (hexPart.empty()) {
    return false;
  }
  std::uint64_t val = 0;
  for (char c : hexPart) {
    const int d = hexVal(c);
    if (d < 0) {
      return false;
    }
    if (val > (std::numeric_limits<std::uint64_t>::max() >> 4)) {
      return false;
    }
    val = (val << 4) | static_cast<std::uint64_t>(d);
  }
  if (val > std::numeric_limits<std::size_t>::max()) {
    return false;
  }
  outSize = static_cast<std::size_t>(val);
  return true;
}

bool parseHttpStatusLine(std::string_view line, int& outStatus) noexcept {
  outStatus = 0;
  // Minimum: "HTTP/1.1 200" (12 chars)
  if (line.size() < 12U) {
    return false;
  }
  if (line.substr(0, 7) != "HTTP/1." || (line[7] != '0' && line[7] != '1') || line[8] != ' ') {
    return false;
  }
  if (line[9] < '1' || line[9] > '5' || line[10] < '0' || line[10] > '9' ||
      line[11] < '0' || line[11] > '9') {
    return false;
  }
  if (line.size() > 12U && line[12] != ' ') {
    return false;
  }
  outStatus = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
  return true;
}

bool writeRawStr(IByteStream& s, std::string_view sv) noexcept {
  if (sv.empty()) {
    return true;
  }
  return s.writeAll(reinterpret_cast<const std::uint8_t*>(sv.data()), sv.size());
}

struct StreamScopeCloser {
  IByteStream* stream{nullptr};
  ~StreamScopeCloser() noexcept {
    if (stream != nullptr) {
      stream->close();
    }
  }
};

}  // namespace

bool StreamHttpTransport::readExactBytes(std::uint8_t* dst,
                                         std::size_t len,
                                         std::uint64_t deadlineMs) noexcept {
  std::size_t got = 0U;
  while (got < len) {
    const std::ptrdiff_t n = stream_->readAvailable(dst + got, len - got);
    if (n < 0) {
      return false;
    }
    if (n > 0) {
      got += static_cast<std::size_t>(n);
      continue;
    }
    if (stream_->monotonicMs() >= deadlineMs) {
      return false;
    }
#if defined(ARDUINO_ARCH_ESP8266)
    yield();
#endif
  }
  return true;
}

StreamHttpTransport::LineStatus StreamHttpTransport::readHeaderLine(
    std::size_t& outLen,
    std::uint64_t deadlineMs) noexcept {
  outLen = 0U;
  std::size_t len = 0U;
  bool overflow = false;
  for (;;) {
    std::uint8_t b = 0U;
    const std::ptrdiff_t n = stream_->readAvailable(&b, 1U);
    if (n < 0) {
      return LineStatus::IoError;
    }
    if (n == 0) {
      if (stream_->monotonicMs() >= deadlineMs) {
        return LineStatus::IoError;
      }
#if defined(ARDUINO_ARCH_ESP8266)
      yield();
#endif
      continue;
    }
    if (b == '\n') {
      if (overflow) {
        return LineStatus::TooLong;
      }
      if (len > 0U && lineBuf_[len - 1U] == '\r') {
        --len;
      }
      lineBuf_[len] = '\0';
      outLen = len;
      return LineStatus::Ok;
    }
    if (len < kLineBufBytes) {
      lineBuf_[len++] = static_cast<char>(b);
    } else {
      overflow = true;
    }
  }
}

THINGSLINK_CERT_NOINLINE Error StreamHttpTransport::sendPostRequest(
    const HttpPostRequest& req) noexcept {
  const char* path = (epBuf_.basePath[0] != '\0') ? epBuf_.basePath : "/";
  const std::uint16_t defaultPort = epBuf_.useTls ? 443U : 80U;
  char numBuf[24]{};

  if (!writeRawStr(*stream_, "POST ") ||
      !writeRawStr(*stream_, path) ||
      !writeRawStr(*stream_, " HTTP/1.1\r\nHost: ") ||
      !writeRawStr(*stream_, epBuf_.host)) {
    return Error::TransportFailed;
  }
  if (epBuf_.port != defaultPort) {
    const int n = std::snprintf(numBuf, sizeof(numBuf), ":%u", static_cast<unsigned>(epBuf_.port));
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(numBuf) ||
        !writeRawStr(*stream_, std::string_view(numBuf, static_cast<std::size_t>(n)))) {
      return Error::TransportFailed;
    }
  }
  const int lenChars = std::snprintf(numBuf, sizeof(numBuf), "%lu",
                                     static_cast<unsigned long>(req.bodyLen));
  if (lenChars <= 0 || static_cast<std::size_t>(lenChars) >= sizeof(numBuf)) {
    return Error::TransportFailed;
  }

  if (!writeRawStr(*stream_, "\r\nContent-Type: application/json\r\nContent-Length: ") ||
      !writeRawStr(*stream_, std::string_view(numBuf, static_cast<std::size_t>(lenChars))) ||
      !writeRawStr(*stream_, "\r\n")) {
    return Error::TransportFailed;
  }
  if (req.projectKeyHeader[0] != '\0') {
    if (!writeRawStr(*stream_, "Project-Key: ") ||
        !writeRawStr(*stream_, req.projectKeyHeader) ||
        !writeRawStr(*stream_, "\r\n")) {
      return Error::TransportFailed;
    }
  }
  if (!writeRawStr(*stream_, "Connection: close\r\n\r\n")) {
    return Error::TransportFailed;
  }
  if (req.bodyLen > 0U &&
      !stream_->writeAll(reinterpret_cast<const std::uint8_t*>(req.body), req.bodyLen)) {
    return Error::TransportFailed;
  }
  return Error::Ok;
}

THINGSLINK_CERT_NOINLINE Error StreamHttpTransport::readChunkedBody(
    HttpPostResponse& resp,
    std::uint64_t deadlineMs) noexcept {
  std::size_t totalRead = 0U;
  for (;;) {
    std::size_t lineLen = 0U;
    if (readHeaderLine(lineLen, deadlineMs) != LineStatus::Ok) {
      resp.clear();
      return Error::TransportFailed;
    }
    std::size_t chunkLen = 0U;
    if (!parseChunkSizeHex(std::string_view(lineBuf_, lineLen), chunkLen)) {
      resp.clear();
      return Error::TransportFailed;
    }
    if (chunkLen == 0U) {
      // Consume optional trailer lines through final empty CRLF line.
      for (int trailers = 0; trailers < 32; ++trailers) {
        std::size_t trLen = 0U;
        const LineStatus st = readHeaderLine(trLen, deadlineMs);
        if (st == LineStatus::IoError) {
          resp.clear();
          return Error::TransportFailed;
        }
        if (st == LineStatus::Ok && trLen == 0U) {
          resp.bodyLen = totalRead;
          resp.body[totalRead] = '\0';
          resp.truncated = false;
          return Error::Ok;
        }
      }
      resp.clear();
      return Error::TransportFailed;
    }
    if (chunkLen > kMaxHttpResponseBytes - totalRead) {
      resp.clear();
      resp.truncated = true;
      return Error::TooLarge;
    }
    if (!readExactBytes(reinterpret_cast<std::uint8_t*>(resp.body + totalRead),
                        chunkLen, deadlineMs)) {
      resp.clear();
      return Error::TransportFailed;
    }
    totalRead += chunkLen;
    std::uint8_t crlf[2]{};
    if (!readExactBytes(crlf, sizeof(crlf), deadlineMs) || crlf[0] != '\r' || crlf[1] != '\n') {
      resp.clear();
      return Error::TransportFailed;
    }
  }
}

THINGSLINK_CERT_NOINLINE Error StreamHttpTransport::readFixedBody(
    std::size_t contentLen,
    HttpPostResponse& resp,
    std::uint64_t deadlineMs) noexcept {
  if (contentLen > kMaxHttpResponseBytes) {
    resp.clear();
    resp.truncated = true;
    return Error::TooLarge;
  }
  if (contentLen > 0U &&
      !readExactBytes(reinterpret_cast<std::uint8_t*>(resp.body), contentLen, deadlineMs)) {
    resp.clear();
    return Error::TransportFailed;
  }
  resp.bodyLen = contentLen;
  resp.body[contentLen] = '\0';
  resp.truncated = false;
  return Error::Ok;
}

THINGSLINK_CERT_NOINLINE Error StreamHttpTransport::readUntilCloseBody(
    HttpPostResponse& resp,
    std::uint64_t deadlineMs) noexcept {
  std::size_t totalRead = 0U;
  for (;;) {
    if (totalRead < kMaxHttpResponseBytes) {
      const std::ptrdiff_t n = stream_->readAvailable(
          reinterpret_cast<std::uint8_t*>(resp.body + totalRead),
          kMaxHttpResponseBytes - totalRead);
      if (n < 0) {
        resp.bodyLen = totalRead;
        resp.body[totalRead] = '\0';
        resp.truncated = false;
        return Error::Ok;
      }
      if (n > 0) {
        totalRead += static_cast<std::size_t>(n);
        continue;
      }
    } else {
      std::uint8_t probe = 0U;
      const std::ptrdiff_t n = stream_->readAvailable(&probe, 1U);
      secureZero(&probe, sizeof(probe));
      if (n < 0) {
        resp.bodyLen = totalRead;
        resp.body[totalRead] = '\0';
        resp.truncated = false;
        return Error::Ok;
      }
      if (n > 0) {
        resp.clear();
        resp.truncated = true;
        return Error::TooLarge;
      }
    }
    if (stream_->monotonicMs() >= deadlineMs) {
      resp.clear();
      return Error::TransportFailed;
    }
#if defined(ARDUINO_ARCH_ESP8266)
    yield();
#endif
  }
}

Error StreamHttpTransport::postJson(const HttpPostRequest& req, HttpPostResponse& resp) noexcept {
  resp.clear();
  if (stream_ == nullptr) {
    return Error::Unsupported;
  }
  if (req.url[0] == '\0') {
    return Error::InvalidArgument;
  }

  epBuf_.clear();
  const Error urlErr = parseHttpUrlBounded(std::string_view(req.url), !req.useTls,
                                           HttpPostRequest::kMaxRequestUrlBytes, epBuf_);
  if (urlErr != Error::Ok) {
    return urlErr;
  }

  // Always close stream before returning to release TLS buffers immediately.
  StreamScopeCloser closer{stream_};

  const Error connErr = stream_->connect(
      epBuf_.host, epBuf_.port, epBuf_.useTls,
      req.caCertPem, req.allowInsecureSkipVerify, req.timeoutMs);
  if (connErr != Error::Ok) {
    return connErr;
  }

  const std::uint64_t startMs = stream_->monotonicMs();
  const std::uint64_t timeout = (req.timeoutMs > 0U) ? req.timeoutMs : kDefaultHttpTimeoutMs;
  const std::uint64_t deadlineMs =
      (timeout > std::numeric_limits<std::uint64_t>::max() - startMs)
          ? std::numeric_limits<std::uint64_t>::max()
          : (startMs + timeout);

  const Error txErr = sendPostRequest(req);
  if (txErr != Error::Ok) {
    return txErr;
  }

  // Read and validate HTTP/1.x status line.
  std::size_t statusLen = 0U;
  if (readHeaderLine(statusLen, deadlineMs) != LineStatus::Ok) {
    return Error::TransportFailed;
  }
  int statusCode = 0;
  if (!parseHttpStatusLine(std::string_view(lineBuf_, statusLen), statusCode)) {
    return Error::TransportFailed;
  }

  // Read response headers (never follow 3xx redirects to protect secrets).
  bool hasContentLength = false;
  std::uint64_t contentLength = 0ULL;
  bool isChunked = false;
  bool headerDone = false;

  for (int headerCount = 0; headerCount < 64; ++headerCount) {
    std::size_t lineLen = 0U;
    const LineStatus st = readHeaderLine(lineLen, deadlineMs);
    if (st == LineStatus::IoError) {
      return Error::TransportFailed;
    }
    if (st == LineStatus::TooLong) {
      // Ignore oversized non-essential headers (e.g., long Set-Cookie / CSP).
      continue;
    }
    if (lineLen == 0U) {
      headerDone = true;
      break;
    }
    const std::string_view line(lineBuf_, lineLen);
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
      continue;
    }
    const std::string_view name = trimHttpOws(line.substr(0, colon));
    const std::string_view value = trimHttpOws(line.substr(colon + 1U));
    if (asciiEqualsIgnoreCase(name, "Content-Length")) {
      std::uint64_t parsedLen = 0ULL;
      if (!parseUnsignedDec(value, parsedLen)) {
        return Error::TransportFailed;
      }
      if (hasContentLength && parsedLen != contentLength) {
        return Error::TransportFailed;
      }
      hasContentLength = true;
      contentLength = parsedLen;
    } else if (asciiEqualsIgnoreCase(name, "Transfer-Encoding")) {
      if (asciiContainsTokenIgnoreCase(value, "chunked")) {
        isChunked = true;
      }
    }
  }

  if (!headerDone) {
    return Error::TransportFailed;
  }

  resp.statusCode = statusCode;
  if (statusCode == 204 || statusCode == 304 || (statusCode >= 100 && statusCode < 200)) {
    resp.bodyLen = 0U;
    resp.body[0] = '\0';
    resp.truncated = false;
    return Error::Ok;
  }

  Error bodyErr = Error::Ok;
  if (isChunked) {
    bodyErr = readChunkedBody(resp, deadlineMs);
  } else if (hasContentLength) {
    if (contentLength > kMaxHttpResponseBytes) {
      resp.clear();
      resp.truncated = true;
      return Error::TooLarge;
    }
    bodyErr = readFixedBody(static_cast<std::size_t>(contentLength), resp, deadlineMs);
  } else {
    bodyErr = readUntilCloseBody(resp, deadlineMs);
  }
  if (bodyErr != Error::Ok) {
    return bodyErr;
  }
  resp.statusCode = statusCode;
  return Error::Ok;
}

// --- ESP32 HTTPS Transport ---

#if defined(ARDUINO_ARCH_ESP32)

namespace {

struct Esp32HttpEventContext {
  bool tlsCertVerifyFailed{false};
};

esp_err_t esp32HttpEventHandler(esp_http_client_event_t* evt) noexcept {
  if (evt != nullptr && evt->event_id == HTTP_EVENT_ERROR && evt->user_data != nullptr &&
      evt->data != nullptr && evt->data_len >= static_cast<int>(sizeof(esp_tls_last_error_t))) {
    auto* ctx = static_cast<Esp32HttpEventContext*>(evt->user_data);
    const auto* tlsErr = static_cast<const esp_tls_last_error_t*>(evt->data);
    if (tlsErr->esp_tls_flags != 0 ||
        tlsErr->esp_tls_error_code == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ||
        tlsErr->esp_tls_error_code == -MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ||
        tlsErr->last_error == ESP_ERR_MBEDTLS_X509_CRT_PARSE_FAILED ||
        tlsErr->last_error == ESP_ERR_MBEDTLS_CERT_PARTLY_OK) {
      ctx->tlsCertVerifyFailed = true;
    }
  }
  return ESP_OK;
}

}  // namespace

Error Esp32HttpTransport::postJson(const HttpPostRequest& req, HttpPostResponse& resp) noexcept {
  resp.clear();
  if (req.url[0] == '\0') {
    return Error::InvalidArgument;
  }

  // Fail-closed TLS trust check before allocating client resources.
  if (req.useTls && req.caCertPem == nullptr && !req.allowInsecureSkipVerify) {
#if !THINGSLINK_HTTP_HAS_ESP_CRT_BUNDLE
    return Error::TlsFailed;
#endif
  }

  Esp32HttpEventContext evtCtx{};
  esp_http_client_config_t cfg{};
  cfg.url = req.url;
  cfg.method = HTTP_METHOD_POST;
  cfg.timeout_ms = static_cast<int>(req.timeoutMs);
  cfg.disable_auto_redirect = true;
  cfg.max_redirection_count = 0;
  cfg.event_handler = &esp32HttpEventHandler;
  cfg.user_data = &evtCtx;

  if (req.useTls) {
    if (req.caCertPem != nullptr) {
      cfg.cert_pem = req.caCertPem;
    } else if (!req.allowInsecureSkipVerify) {
#if THINGSLINK_HTTP_HAS_ESP_CRT_BUNDLE
      cfg.crt_bundle_attach = esp_crt_bundle_attach;
#else
      return Error::TlsFailed;
#endif
    }
    cfg.skip_cert_common_name_check = req.allowInsecureSkipVerify;
  }

  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client == nullptr) {
    return Error::TransportFailed;
  }

  Error result = Error::TransportFailed;
  do {
    if (esp_http_client_set_header(client, "Content-Type", "application/json") != ESP_OK) {
      break;
    }
    if (req.projectKeyHeader[0] != '\0') {
      if (esp_http_client_set_header(client, "Project-Key", req.projectKeyHeader) != ESP_OK) {
        break;
      }
    }

    if (esp_http_client_open(client, static_cast<int>(req.bodyLen)) != ESP_OK) {
      result = (req.useTls && evtCtx.tlsCertVerifyFailed) ? Error::TlsFailed
                                                          : Error::TransportFailed;
      break;
    }

    std::size_t totalWritten = 0;
    bool writeFailed = false;
    while (totalWritten < req.bodyLen) {
      const int n = esp_http_client_write(client, req.body + totalWritten,
                                          static_cast<int>(req.bodyLen - totalWritten));
      if (n <= 0) {
        writeFailed = true;
        break;
      }
      totalWritten += static_cast<std::size_t>(n);
    }
    if (writeFailed) {
      result = (req.useTls && evtCtx.tlsCertVerifyFailed) ? Error::TlsFailed
                                                          : Error::TransportFailed;
      break;
    }

    const std::int64_t contentLen = esp_http_client_fetch_headers(client);
    if (contentLen < 0) {
      result = (req.useTls && evtCtx.tlsCertVerifyFailed) ? Error::TlsFailed
                                                          : Error::TransportFailed;
      break;
    }
    if (contentLen > static_cast<std::int64_t>(kMaxHttpResponseBytes)) {
      resp.clear();
      resp.truncated = true;
      result = Error::TooLarge;
      break;
    }

    std::size_t totalRead = 0;
    bool readError = false;
    bool overflow = false;
    while (totalRead < kMaxHttpResponseBytes) {
      const int n = esp_http_client_read(client, resp.body + totalRead,
                                         static_cast<int>(kMaxHttpResponseBytes - totalRead));
      if (n < 0) {
        readError = true;
        break;
      }
      if (n == 0) {
        break;
      }
      totalRead += static_cast<std::size_t>(n);
    }
    if (!readError && totalRead == kMaxHttpResponseBytes) {
      char extraByte = 0;
      const int probe = esp_http_client_read(client, &extraByte, 1);
      secureZero(&extraByte, sizeof(extraByte));
      if (probe < 0) {
        readError = true;
      } else if (probe > 0) {
        overflow = true;
      }
    }

    if (readError) {
      resp.clear();
      result = (req.useTls && evtCtx.tlsCertVerifyFailed) ? Error::TlsFailed
                                                          : Error::TransportFailed;
      break;
    }
    if (overflow) {
      resp.clear();
      resp.truncated = true;
      result = Error::TooLarge;
      break;
    }
    if (!esp_http_client_is_complete_data_received(client) ||
        (contentLen > 0 && totalRead != static_cast<std::size_t>(contentLen))) {
      resp.clear();
      result = Error::TransportFailed;
      break;
    }

    resp.statusCode = esp_http_client_get_status_code(client);
    resp.bodyLen = totalRead;
    resp.body[totalRead] = '\0';
    resp.truncated = false;
    result = Error::Ok;
  } while (false);

  esp_http_client_close(client);
  esp_http_client_cleanup(client);
  return result;
}

#endif  // defined(ARDUINO_ARCH_ESP32)

}  // namespace thingslink::esp
