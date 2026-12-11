#ifndef THINGSLINK_ESP32_STUB_DNSSERVER_H
#define THINGSLINK_ESP32_STUB_DNSSERVER_H

#include <WiFi.h>

#include <cstdint>

class DNSServer {
 public:
  DNSServer() noexcept = default;
  bool start(std::uint16_t port, const String& domainName, const IPAddress& resolvedIP) noexcept;
  void stop() noexcept;
  void processNextRequest() noexcept;
};

#endif  // THINGSLINK_ESP32_STUB_DNSSERVER_H
