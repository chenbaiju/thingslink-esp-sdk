#ifndef THINGSLINK_ESP32_STUB_WIFI_H
#define THINGSLINK_ESP32_STUB_WIFI_H

#include <Arduino.h>
#include <esp_idf_version.h>

#include <cstdint>

typedef enum {
  WL_NO_SHIELD = 255,
  WL_IDLE_STATUS = 0,
  WL_NO_SSID_AVAIL = 1,
  WL_SCAN_COMPLETED = 2,
  WL_CONNECTED = 3,
  WL_CONNECT_FAILED = 4,
  WL_CONNECTION_LOST = 5,
  WL_DISCONNECTED = 6
} wl_status_t;

typedef enum {
  WIFI_MODE_NULL = 0,
  WIFI_MODE_STA = 1,
  WIFI_MODE_AP = 2,
  WIFI_MODE_APSTA = 3
} wifi_mode_t;

typedef enum {
  WIFI_AUTH_OPEN = 0,
  WIFI_AUTH_WEP,
  WIFI_AUTH_WPA_PSK,
  WIFI_AUTH_WPA2_PSK,
  WIFI_AUTH_WPA_WPA2_PSK,
  WIFI_AUTH_WPA2_ENTERPRISE,
  WIFI_AUTH_WPA3_PSK,
  WIFI_AUTH_WPA2_WPA3_PSK
} wifi_auth_mode_t;

#define WIFI_STA WIFI_MODE_STA
#define WIFI_AP WIFI_MODE_AP
#define WIFI_AP_STA WIFI_MODE_APSTA

class IPAddress {
 public:
  IPAddress() noexcept = default;
  IPAddress(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) noexcept
      : octets_{a, b, c, d} {}
  String toString() const noexcept;
  std::uint8_t operator[](int index) const noexcept {
    return (index >= 0 && index < 4) ? octets_[index] : 0U;
  }

 private:
  std::uint8_t octets_[4]{0, 0, 0, 0};
};

class WiFiClass {
 public:
  wl_status_t status() noexcept;
  bool mode(wifi_mode_t m) noexcept;
  bool setAutoReconnect(bool autoReconnect) noexcept;
  wl_status_t begin(const char* ssid, const char* passphrase = nullptr) noexcept;
  bool disconnect(bool wifioff = false, bool eraseap = false) noexcept;
  bool softAP(const char* ssid, const char* passphrase = nullptr) noexcept;
  bool softAPdisconnect(bool wifioff = false) noexcept;
  IPAddress softAPIP() noexcept;
  IPAddress localIP() noexcept;
  String SSID() noexcept;
  String SSID(std::uint8_t networkItem) noexcept;
  std::int8_t RSSI() noexcept;
  std::int32_t RSSI(std::uint8_t networkItem) noexcept;
  wifi_auth_mode_t encryptionType(std::uint8_t networkItem) noexcept;
  std::int16_t scanNetworks(bool async = false, bool show_hidden = false) noexcept;
  void scanDelete() noexcept;
};

extern WiFiClass WiFi;

class WiFiClient {
 public:
  WiFiClient() noexcept = default;
  explicit operator bool() const noexcept;
  std::uint8_t connected() noexcept;
  int available() noexcept;
  int read(std::uint8_t* buf, std::size_t size) noexcept;
  std::size_t write(const std::uint8_t* buf, std::size_t size) noexcept;
  void stop() noexcept;
};

class WiFiServer {
 public:
  explicit WiFiServer(std::uint16_t port = 80U) noexcept { (void)port; }
  void begin(std::uint16_t port = 0U) noexcept;
  void stop() noexcept;
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  WiFiClient accept() noexcept;
#else
  WiFiClient available() noexcept;
#endif
};

class WiFiUDP {
 public:
  WiFiUDP() noexcept = default;
  std::uint8_t begin(std::uint16_t port) noexcept;
  void stop() noexcept;
  int parsePacket() noexcept;
  int read(unsigned char* buffer, std::size_t len) noexcept;
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  void clear() noexcept;
#else
  void flush() noexcept;
#endif
  IPAddress remoteIP() noexcept;
  std::uint16_t remotePort() noexcept;
  int beginPacket(IPAddress ip, std::uint16_t port) noexcept;
  std::size_t write(const std::uint8_t* buffer, std::size_t size) noexcept;
  int endPacket() noexcept;
};

#endif  // THINGSLINK_ESP32_STUB_WIFI_H
