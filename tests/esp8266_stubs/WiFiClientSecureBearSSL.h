#ifndef THINGSLINK_ESP8266_STUB_WIFICLIENT_SECURE_BEARSSL_H
#define THINGSLINK_ESP8266_STUB_WIFICLIENT_SECURE_BEARSSL_H

#include <WiFiClient.h>

#include <cstddef>
#include <cstdint>

namespace BearSSL {

class X509List {
 public:
  X509List() noexcept = default;
  explicit X509List(const char* pemCert) noexcept;
  ~X509List() noexcept = default;

  bool append(const char* pemCert) noexcept;
  std::size_t getCount() const noexcept;

 private:
  void* certs_{nullptr};
  std::size_t count_{0U};
};

class WiFiClientSecure : public WiFiClient {
 public:
  WiFiClientSecure() noexcept = default;
  ~WiFiClientSecure() noexcept override = default;

  void setBufferSizes(int recv, int xmit) noexcept;
  void setTrustAnchors(const X509List* ta) noexcept;
  void setInsecure() noexcept;
  int getLastSSLError(char* dest = nullptr, std::size_t len = 0) const noexcept;

 private:
  void* ctx_{nullptr};
  int rxBufSize_{0};
  int txBufSize_{0};
};

}  // namespace BearSSL

#endif  // THINGSLINK_ESP8266_STUB_WIFICLIENT_SECURE_BEARSSL_H
