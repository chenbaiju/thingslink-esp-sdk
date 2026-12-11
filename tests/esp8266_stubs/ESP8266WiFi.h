#ifndef THINGSLINK_ESP8266_STUB_WIFI_H
#define THINGSLINK_ESP8266_STUB_WIFI_H

#include <Arduino.h>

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

typedef enum WiFiMode {
  WIFI_OFF = 0,
  WIFI_STA = 1,
  WIFI_AP = 2,
  WIFI_AP_STA = 3
} WiFiMode_t;

enum wl_enc_type {
  ENC_TYPE_WEP = 5,
  ENC_TYPE_TKIP = 2,
  ENC_TYPE_CCMP = 4,
  ENC_TYPE_NONE = 7,
  ENC_TYPE_AUTO = 8
};

class IPAddress {
 public:
  IPAddress() noexcept = default;
  IPAddress(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) noexcept
      : octets_{a, b, c, d} {}
  String toString() const noexcept;

 private:
  std::uint8_t octets_[4]{0, 0, 0, 0};
};

class ESP8266WiFiClass {
 public:
  wl_status_t status() noexcept;
  bool mode(WiFiMode_t m) noexcept;
  wl_status_t begin(const char* ssid, const char* passphrase = nullptr) noexcept;
  bool disconnect(bool wifioff = false) noexcept;
  std::uint8_t* macAddress(std::uint8_t* mac) noexcept;
  bool softAP(const char* ssid, const char* passphrase = nullptr) noexcept;
  bool softAPdisconnect(bool wifioff = false) noexcept;
  IPAddress softAPIP() noexcept;
  IPAddress localIP() noexcept;
  String SSID() noexcept;
  String SSID(std::uint8_t networkItem) noexcept;
  std::int32_t RSSI() noexcept;
  std::int32_t RSSI(std::uint8_t networkItem) noexcept;
  std::uint8_t encryptionType(std::uint8_t networkItem) noexcept;
  std::int8_t scanNetworks(bool async = false, bool show_hidden = false) noexcept;
  void scanDelete() noexcept;
};

extern ESP8266WiFiClass WiFi;

#endif  // THINGSLINK_ESP8266_STUB_WIFI_H
