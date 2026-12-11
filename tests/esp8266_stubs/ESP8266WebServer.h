#ifndef THINGSLINK_ESP8266_STUB_WEBSERVER_H
#define THINGSLINK_ESP8266_STUB_WEBSERVER_H

#include <Arduino.h>

#include <cstddef>
#include <cstdint>

enum HTTPMethod {
  HTTP_ANY = 0,
  HTTP_GET,
  HTTP_HEAD,
  HTTP_POST,
  HTTP_PUT,
  HTTP_PATCH,
  HTTP_DELETE,
  HTTP_OPTIONS
};

class ESP8266WebServer {
 public:
  using THandlerFunction = void (*)();

  explicit ESP8266WebServer(int port = 80) noexcept;
  void begin() noexcept;
  void begin(std::uint16_t port) noexcept;
  void stop() noexcept;
  void handleClient() noexcept;
  void onNotFound(THandlerFunction fn) noexcept;

  HTTPMethod method() const noexcept;
  String uri() const noexcept;
  String arg(const char* name) const noexcept;
  void sendHeader(const String& name, const String& value, bool first = false) noexcept;
  void send(int code, const char* content_type = nullptr, const String& content = String("")) noexcept;
  void send_P(int code, const char* content_type, const char* content, std::size_t contentLength) noexcept;
};

#endif  // THINGSLINK_ESP8266_STUB_WEBSERVER_H
