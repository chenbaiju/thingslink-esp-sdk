#ifndef THINGSLINK_ESP8266_STUB_WIFICLIENT_H
#define THINGSLINK_ESP8266_STUB_WIFICLIENT_H

#include <cstddef>
#include <cstdint>

class WiFiClient {
 public:
  WiFiClient() noexcept = default;
  virtual ~WiFiClient() noexcept = default;

  virtual int connect(const char* host, std::uint16_t port) noexcept;
  virtual void stop() noexcept;
  virtual std::uint8_t connected() noexcept;
  virtual std::size_t write(const std::uint8_t* buf, std::size_t size) noexcept;
  virtual int available() noexcept;
  virtual int read(std::uint8_t* buf, std::size_t size) noexcept;
  void setTimeout(std::uint32_t timeoutMs) noexcept;
};

#endif  // THINGSLINK_ESP8266_STUB_WIFICLIENT_H
