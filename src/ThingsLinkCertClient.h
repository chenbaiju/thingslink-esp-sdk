#ifndef THINGSLINK_ESP_SDK_CERT_CLIENT_H
#define THINGSLINK_ESP_SDK_CERT_CLIENT_H

#include "ThingsLinkConfig.h"
#include "ThingsLinkTransport.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace thingslink::esp {

inline constexpr std::size_t kMaxHttpPathBytes = kMaxEndpointUrlBytes + 64;

struct ParsedHttpEndpoint {
  bool useTls{true};
  std::uint16_t port{443};
  char host[kMaxHostBytes + 1]{};
  char basePath[kMaxHttpPathBytes + 1]{};

  void clear() noexcept {
    useTls = true;
    port = 443;
    host[0] = '\0';
    basePath[0] = '\0';
  }
};

struct HttpPostRequest {
  static constexpr std::size_t kMaxRequestUrlBytes = kMaxHttpPathBytes;
#if defined(ARDUINO_ARCH_ESP8266)
  static constexpr std::size_t kMaxRequestBodyBytes = 1024;
#else
  static constexpr std::size_t kMaxRequestBodyBytes = 1536;
#endif

  char url[kMaxRequestUrlBytes + 1]{};
  char projectKeyHeader[kMaxProjectKeyBytes + 1]{};
  char body[kMaxRequestBodyBytes + 1]{};
  std::size_t bodyLen{0};
  bool useTls{true};
  bool allowInsecureSkipVerify{false};
  const char* caCertPem{nullptr};
  std::uint32_t timeoutMs{kDefaultHttpTimeoutMs};

  HttpPostRequest() noexcept = default;
  HttpPostRequest(const HttpPostRequest&) noexcept = default;
  HttpPostRequest& operator=(const HttpPostRequest&) noexcept = default;
  ~HttpPostRequest() noexcept { clear(); }

  void clear() noexcept {
    url[0] = '\0';
    secureZero(projectKeyHeader, sizeof(projectKeyHeader));
    secureZero(body, sizeof(body));
    bodyLen = 0;
    useTls = true;
    allowInsecureSkipVerify = false;
    caCertPem = nullptr;
    timeoutMs = kDefaultHttpTimeoutMs;
  }
};

struct HttpPostResponse {
  int statusCode{0};
  bool truncated{false};
  char body[kMaxHttpResponseBytes + 1]{};
  std::size_t bodyLen{0};

  HttpPostResponse() noexcept = default;
  HttpPostResponse(const HttpPostResponse&) noexcept = default;
  HttpPostResponse& operator=(const HttpPostResponse&) noexcept = default;
  ~HttpPostResponse() noexcept { clear(); }

  void clear() noexcept {
    statusCode = 0;
    truncated = false;
    bodyLen = 0;
    secureZero(body, sizeof(body));
  }
};

struct CertificateResult {
  int httpStatus{0};
  int backendErrorCode{0};
  char accessToken[kMaxAccessTokenBytes + 1]{};
  char protocolDeviceKey[65]{};
  char deviceId[65]{};
  char deviceName[129]{};

  CertificateResult() noexcept = default;
  CertificateResult(const CertificateResult&) noexcept = default;
  CertificateResult& operator=(const CertificateResult&) noexcept = default;
  ~CertificateResult() noexcept { clear(); }

  void clear() noexcept {
    httpStatus = 0;
    backendErrorCode = 0;
    secureZero(accessToken, sizeof(accessToken));
    secureZero(protocolDeviceKey, sizeof(protocolDeviceKey));
    secureZero(deviceId, sizeof(deviceId));
    secureZero(deviceName, sizeof(deviceName));
  }
};

struct RegistrationResult {
  int httpStatus{0};
  int backendErrorCode{0};
  char accessToken[kMaxAccessTokenBytes + 1]{};
  char deviceKey[65]{};
  char deviceId[65]{};

  RegistrationResult() noexcept = default;
  RegistrationResult(const RegistrationResult&) noexcept = default;
  RegistrationResult& operator=(const RegistrationResult&) noexcept = default;
  ~RegistrationResult() noexcept { clear(); }

  void clear() noexcept {
    httpStatus = 0;
    backendErrorCode = 0;
    secureZero(accessToken, sizeof(accessToken));
    secureZero(deviceKey, sizeof(deviceKey));
    secureZero(deviceId, sizeof(deviceId));
  }
};

// Pure C++17 validators, URL parser, request builders, and strict response parsers.

bool isValidProductSecret(std::string_view sv) noexcept;

Error parseApiBaseUrl(std::string_view url,
                      bool allowPlaintextHttp,
                      ParsedHttpEndpoint& out) noexcept;

Error buildCertificateRequest(std::string_view apiBaseUrl,
                              std::string_view projectKey,
                              std::string_view deviceKey,
                              std::string_view typeKey,
                              std::string_view productIdentifier,
                              bool allowPlaintextHttp,
                              HttpPostRequest& outReq) noexcept;

Error buildProductRegisterRequest(std::string_view apiBaseUrl,
                                  std::string_view projectCode,
                                  std::string_view productKey,
                                  std::string_view productSecret,
                                  std::string_view deviceKey,
                                  bool allowPlaintextHttp,
                                  HttpPostRequest& outReq) noexcept;

Error buildProductIdentifierRegisterRequest(std::string_view apiBaseUrl,
                                            std::string_view projectCode,
                                            std::string_view productIdentifier,
                                            std::string_view productSecret,
                                            std::string_view deviceKey,
                                            bool allowPlaintextHttp,
                                            HttpPostRequest& outReq) noexcept;

Error parseCertificateResponse(int httpStatus,
                               std::string_view body,
                               bool truncated,
                               CertificateResult& out) noexcept;

inline Error parseCertificateResponse(int httpStatus,
                                      std::string_view body,
                                      CertificateResult& out) noexcept {
  return parseCertificateResponse(httpStatus, body, false, out);
}

Error parseRegistrationResponse(int httpStatus,
                                std::string_view body,
                                bool truncated,
                                RegistrationResult& out) noexcept;

inline Error parseRegistrationResponse(int httpStatus,
                                       std::string_view body,
                                       RegistrationResult& out) noexcept {
  return parseRegistrationResponse(httpStatus, body, false, out);
}

bool isRetryableProvisioningError(Error err) noexcept;

class IHttpTransport {
 public:
  virtual ~IHttpTransport() noexcept = default;
  virtual Error postJson(const HttpPostRequest& req, HttpPostResponse& resp) noexcept = 0;
};

// Pure C++17 zero-heap HTTP/1.1 bounded POST client over IByteStream (supports chunked & Content-Length).
class StreamHttpTransport final : public IHttpTransport {
 public:
  explicit StreamHttpTransport(IByteStream* stream = nullptr) noexcept : stream_(stream) {}
  ~StreamHttpTransport() noexcept override = default;

  StreamHttpTransport(const StreamHttpTransport&) = delete;
  StreamHttpTransport& operator=(const StreamHttpTransport&) = delete;
  StreamHttpTransport(StreamHttpTransport&&) = delete;
  StreamHttpTransport& operator=(StreamHttpTransport&&) = delete;

  void setStream(IByteStream* stream) noexcept { stream_ = stream; }
  Error postJson(const HttpPostRequest& req, HttpPostResponse& resp) noexcept override;

 private:
  static constexpr std::size_t kLineBufBytes = 256;

  enum class LineStatus : std::uint8_t {
    Ok = 0,
    TooLong,
    IoError
  };

  bool readExactBytes(std::uint8_t* dst, std::size_t len, std::uint64_t deadlineMs) noexcept;
  LineStatus readHeaderLine(std::size_t& outLen, std::uint64_t deadlineMs) noexcept;
  Error sendPostRequest(const HttpPostRequest& req) noexcept;
  Error readChunkedBody(HttpPostResponse& resp, std::uint64_t deadlineMs) noexcept;
  Error readFixedBody(std::size_t contentLen, HttpPostResponse& resp, std::uint64_t deadlineMs) noexcept;
  Error readUntilCloseBody(HttpPostResponse& resp, std::uint64_t deadlineMs) noexcept;

  IByteStream* stream_{nullptr};
  ParsedHttpEndpoint epBuf_{};
  char lineBuf_[kLineBufBytes + 1]{};
};

#if defined(ARDUINO_ARCH_ESP32)

class Esp32HttpTransport final : public IHttpTransport {
 public:
  Esp32HttpTransport() noexcept = default;
  ~Esp32HttpTransport() noexcept override = default;

  Error postJson(const HttpPostRequest& req, HttpPostResponse& resp) noexcept override;
};

#elif defined(ARDUINO_ARCH_ESP8266)

class Esp8266HttpTransport final : public IHttpTransport {
 public:
  Esp8266HttpTransport() noexcept : engine_(&stream_) {}
  ~Esp8266HttpTransport() noexcept override { stream_.close(); }

  Esp8266HttpTransport(const Esp8266HttpTransport&) = delete;
  Esp8266HttpTransport& operator=(const Esp8266HttpTransport&) = delete;
  Esp8266HttpTransport(Esp8266HttpTransport&&) = delete;
  Esp8266HttpTransport& operator=(Esp8266HttpTransport&&) = delete;

  Error postJson(const HttpPostRequest& req, HttpPostResponse& resp) noexcept override {
    return engine_.postJson(req, resp);
  }

 private:
  Esp8266ByteStream stream_{};
  StreamHttpTransport engine_;
};

#endif

class ThingsLinkCertClient {
 public:
  ThingsLinkCertClient() noexcept = default;
  explicit ThingsLinkCertClient(IHttpTransport* http) noexcept : http_(http) {}
  ~ThingsLinkCertClient() noexcept {
    reqBuf_.clear();
    respBuf_.clear();
  }

  ThingsLinkCertClient(const ThingsLinkCertClient&) = delete;
  ThingsLinkCertClient& operator=(const ThingsLinkCertClient&) = delete;
  ThingsLinkCertClient(ThingsLinkCertClient&&) = delete;
  ThingsLinkCertClient& operator=(ThingsLinkCertClient&&) = delete;

  void setTransport(IHttpTransport* http) noexcept { http_ = http; }
  void setCACert(const char* pem) noexcept { caCertPem_ = pem; }
  void setTimeoutMs(std::uint32_t timeoutMs) noexcept {
    timeoutMs_ = (timeoutMs > 0U) ? timeoutMs : kDefaultHttpTimeoutMs;
  }
  void allowInsecureDevelopment(bool allowInsecureTls, bool allowPlaintextHttp = false) noexcept {
    allowInsecureTls_ = allowInsecureTls;
    allowPlaintextHttp_ = allowPlaintextHttp;
  }

  Error fetchProjectCertificate(std::string_view apiBaseUrl,
                                std::string_view projectKey,
                                std::string_view deviceKey,
                                std::string_view typeKey,
                                std::string_view productIdentifier,
                                CertificateResult& out) noexcept;

  Error registerWithProductSecret(std::string_view apiBaseUrl,
                                  std::string_view projectCode,
                                  std::string_view productKey,
                                  std::string_view productSecret,
                                  std::string_view deviceKey,
                                  RegistrationResult& out) noexcept;

  Error registerByProductIdentifier(std::string_view apiBaseUrl,
                                    std::string_view projectCode,
                                    std::string_view productIdentifier,
                                    std::string_view productSecret,
                                    std::string_view deviceKey,
                                    RegistrationResult& out) noexcept;

 private:
  Error executePreparedRequest() noexcept;

  IHttpTransport* http_{nullptr};
  const char* caCertPem_{nullptr};
  bool allowInsecureTls_{false};
  bool allowPlaintextHttp_{false};
  std::uint32_t timeoutMs_{kDefaultHttpTimeoutMs};

  // Class-member buffers keep all method stack frames well below 512 bytes.
  HttpPostRequest reqBuf_{};
  HttpPostResponse respBuf_{};
};

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_CERT_CLIENT_H
