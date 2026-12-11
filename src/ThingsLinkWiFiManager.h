#ifndef THINGSLINK_ESP_SDK_WIFI_MANAGER_H
#define THINGSLINK_ESP_SDK_WIFI_MANAGER_H

#include "ThingsLinkConfig.h"
#include "ThingsLinkMQTT.h"
#include "ThingsLinkProvisioningLock.h"
#include "ThingsLinkStorage.h"
#include "ThingsLinkWiFiRetry.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#if defined(ARDUINO_ARCH_ESP32)
#include <WiFi.h>
#elif defined(ARDUINO_ARCH_ESP8266)
#include <DNSServer.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#endif

namespace thingslink::esp {

inline constexpr std::uint8_t kWifiBlobVersion = 1U;
inline constexpr std::size_t kWifiBlobBytes = 108;

#if !defined(THINGSLINK_MAX_WIFI_SCAN_ENTRIES)
#if defined(ARDUINO_ARCH_ESP8266)
#define THINGSLINK_MAX_WIFI_SCAN_ENTRIES 16
#else
#define THINGSLINK_MAX_WIFI_SCAN_ENTRIES 24
#endif
#endif

inline constexpr std::size_t kMaxWifiScanEntries =
    static_cast<std::size_t>(THINGSLINK_MAX_WIFI_SCAN_ENTRIES);
static_assert(kMaxWifiScanEntries >= 4 && kMaxWifiScanEntries <= 64,
              "THINGSLINK_MAX_WIFI_SCAN_ENTRIES must be within [4, 64]");

inline constexpr std::size_t kMaxPortalRequestBodyBytes = 512;

#if !defined(THINGSLINK_MAX_PORTAL_RESPONSE_BYTES)
#if defined(ARDUINO_ARCH_ESP8266)
#define THINGSLINK_MAX_PORTAL_RESPONSE_BYTES 2048
#else
#define THINGSLINK_MAX_PORTAL_RESPONSE_BYTES 4096
#endif
#endif

inline constexpr std::size_t kMaxPortalResponseBodyBytes =
    static_cast<std::size_t>(THINGSLINK_MAX_PORTAL_RESPONSE_BYTES);
static_assert(kMaxPortalResponseBodyBytes >= 1024 && kMaxPortalResponseBodyBytes <= 4096,
              "THINGSLINK_MAX_PORTAL_RESPONSE_BYTES must be within [1024, 4096]");

inline constexpr std::size_t kMaxPortalPathBytes = 96;
inline constexpr std::uint16_t kDefaultPortalPort = 80U;
inline constexpr std::uint32_t kDefaultPortalConnectTimeoutSec = 20U;
inline constexpr std::uint32_t kDefaultPortalCloseGraceMs = 3000U;
inline constexpr std::uint32_t kMaxPortalCloseGraceMs = 30000U;
inline constexpr int kDefaultMinSignalQuality = 8;

struct StoredWifiCredentials {
  char ssid[kMaxWifiSsidBytes + 1]{};
  char password[kMaxWifiPasswordBytes + 1]{};

  StoredWifiCredentials() noexcept = default;
  StoredWifiCredentials(const StoredWifiCredentials&) noexcept = default;
  StoredWifiCredentials& operator=(const StoredWifiCredentials&) noexcept = default;
  ~StoredWifiCredentials() noexcept { clear(); }

  void clear() noexcept {
    secureZero(ssid, sizeof(ssid));
    secureZero(password, sizeof(password));
  }
};

// Pure C++17 Wi-Fi credential validators, signal quality mapping, and versioned BLOB codec.
bool isValidWifiSsid(std::string_view ssid) noexcept;
bool isValidWifiPassword(std::string_view password) noexcept;
int rssiToSignalQuality(int rssi) noexcept;

Error encodeWifiBlob(const StoredWifiCredentials& creds,
                     std::uint8_t* outBuf,
                     std::size_t outCap,
                     std::size_t& outLen) noexcept;

Error decodeWifiBlob(const std::uint8_t* data,
                     std::size_t len,
                     StoredWifiCredentials& outCreds) noexcept;

// Independent Wi-Fi credential storage interface (separate from MQTT device credentials).
class IWiFiStorage {
 public:
  virtual ~IWiFiStorage() noexcept = default;

  virtual StorageReadStatus loadBlob(std::uint8_t* outBuf,
                                     std::size_t outCap,
                                     std::size_t& outLen) noexcept = 0;

  virtual Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept = 0;

  virtual Error clearBlob() noexcept = 0;
};

// High-level atomic Wi-Fi persistence with mandatory byte-for-byte read-back verification.
class ThingsLinkWifiStorage {
 public:
  static Error save(IWiFiStorage& storage, const StoredWifiCredentials& creds) noexcept;
  static StorageReadStatus load(IWiFiStorage& storage, StoredWifiCredentials& outCreds) noexcept;
  static Error clear(IWiFiStorage& storage) noexcept;
};

#if defined(ARDUINO_ARCH_ESP32)

class Esp32NvsWifiStorage final : public IWiFiStorage {
 public:
  Esp32NvsWifiStorage() noexcept = default;
  ~Esp32NvsWifiStorage() noexcept override = default;

  StorageReadStatus loadBlob(std::uint8_t* outBuf,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept override;

  Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept override;

  Error clearBlob() noexcept override;

 private:
  static constexpr const char* kNamespace = "thingslink";
  static constexpr const char* kKey = "wifi";

  bool ensureInitialized() noexcept;

  bool initialized_{false};
};

#elif defined(ARDUINO_ARCH_ESP8266)

class Esp8266LittleFsWifiStorage final : public IWiFiStorage {
 public:
  Esp8266LittleFsWifiStorage() noexcept = default;
  ~Esp8266LittleFsWifiStorage() noexcept override = default;

  StorageReadStatus loadBlob(std::uint8_t* outBuf,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept override;

  Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept override;

  Error clearBlob() noexcept override;

 private:
  static constexpr const char* kPath = "/tl-wifi.bin";
  static constexpr const char* kTmpPath = "/tl-wifi.new";

  bool ensureMounted() noexcept;

  bool mounted_{false};
};

#endif

enum class PortalHttpMethod : std::uint8_t {
  Get = 0,
  Post,
  Other
};

enum class PortalHttpParseStatus : std::uint8_t {
  Ok = 0,
  Incomplete,
  BadRequest,
  UriTooLong
};

struct ParsedPortalHttpHead {
  PortalHttpMethod method{PortalHttpMethod::Other};
  std::size_t pathOffset{0};
  std::size_t pathLen{0};
  std::size_t headerEndOffset{0};
  std::size_t contentLength{0};
  bool hasContentLength{false};
};

PortalHttpParseStatus parsePortalHttpHead(std::string_view raw,
                                          std::size_t maxPathBytes,
                                          ParsedPortalHttpHead& out) noexcept;

std::size_t buildCaptiveDnsReply(const std::uint8_t* query,
                                 std::size_t queryLen,
                                 const std::uint8_t softApIp[4],
                                 std::uint8_t* outBuf,
                                 std::size_t outCap) noexcept;

enum class PortalStaStatus : std::uint8_t {
  Idle = 0,
  Connecting,
  Connected,
  Failed
};

struct PortalHttpRequest {
  PortalHttpMethod method{PortalHttpMethod::Get};
  std::string_view path;
  std::string_view body;
  std::size_t rawBodyBytes{0};
};

struct PortalHttpResponse {
  int statusCode{200};
  const char* contentType{"application/json; charset=utf-8"};
  bool noStore{true};
  char redirectLocation[128]{};
  const char* staticBody{nullptr};
  std::size_t staticBodyLen{0};
  char body[kMaxPortalResponseBodyBytes + 1]{};
  std::size_t bodyLen{0};

  void clear() noexcept {
    statusCode = 200;
    contentType = "application/json; charset=utf-8";
    noStore = true;
    redirectLocation[0] = '\0';
    staticBody = nullptr;
    staticBodyLen = 0;
    bodyLen = 0;
    body[0] = '\0';
  }

  std::string_view bodyView() const noexcept {
    if (staticBody != nullptr) {
      return std::string_view(staticBody, staticBodyLen);
    }
    return std::string_view(body, bodyLen);
  }
};

using PortalRequestHandler = void (*)(const PortalHttpRequest& req,
                                      PortalHttpResponse& resp,
                                      void* ctx);

struct WifiScanEntry {
  char ssid[kMaxWifiSsidBytes + 1]{};
  std::size_t ssidLen{0};
  int rssi{-100};
  char auth[24]{};
};

// Public-only device diagnostics for GET /api/info (never contains any secret fields).
struct DeviceDiagnostics {
  char chipId[17]{};
  char chipModel[32]{};
  char sdkVersion[24]{};
  char coreOrIdfVer[32]{};
  std::uint32_t cpuFreqMhz{0};
  std::uint32_t flashSize{0};
  std::uint32_t psramSize{0};
  std::uint32_t freeHeap{0};
  std::uint32_t sketchSizeUsed{0};
  std::uint32_t sketchSizeTotal{0};
  std::uint64_t uptimeS{0};
  char macAddress[18]{};
  char softApIp[16]{};
  char staSsid[kMaxWifiSsidBytes + 1]{};
  char localIp[16]{};
  int rssi{0};

  void clear() noexcept {
    std::memset(this, 0, sizeof(*this));
  }
};

class IWiFiPortalPlatform {
 public:
  virtual ~IWiFiPortalPlatform() noexcept = default;

  virtual std::uint64_t monotonicMs() noexcept = 0;
  virtual bool getChipSuffix(char* out, std::size_t cap) noexcept = 0;
  virtual void getDiagnostics(DeviceDiagnostics& out) noexcept = 0;

  virtual bool startSoftAp(const char* ssid, const char* password) noexcept = 0;
  virtual void stopSoftAp() noexcept = 0;
  virtual bool isSoftApActive() const noexcept = 0;

  virtual void startStaConnect(const char* ssid, const char* password) noexcept = 0;
  virtual void disconnectSta() noexcept = 0;
  virtual bool isStaConnected() const noexcept = 0;

  virtual std::size_t scanNetworks(WifiScanEntry* outList, std::size_t maxEntries) noexcept = 0;
  virtual void pollPortalHttp(PortalRequestHandler handler, void* ctx) noexcept = 0;

  virtual void setPortalPort(std::uint16_t port) noexcept { (void)port; }
  virtual void log(LogLevel level, const char* msg) noexcept {
    (void)level;
    (void)msg;
  }
  virtual void yieldPlatform() noexcept {}
};

#if defined(ARDUINO_ARCH_ESP32)

class Esp32WiFiPortalPlatform final : public IWiFiPortalPlatform {
 public:
  Esp32WiFiPortalPlatform() noexcept = default;
  ~Esp32WiFiPortalPlatform() noexcept override;

  Esp32WiFiPortalPlatform(const Esp32WiFiPortalPlatform&) = delete;
  Esp32WiFiPortalPlatform& operator=(const Esp32WiFiPortalPlatform&) = delete;
  Esp32WiFiPortalPlatform(Esp32WiFiPortalPlatform&&) = delete;
  Esp32WiFiPortalPlatform& operator=(Esp32WiFiPortalPlatform&&) = delete;

  std::uint64_t monotonicMs() noexcept override;
  bool getChipSuffix(char* out, std::size_t cap) noexcept override;
  void getDiagnostics(DeviceDiagnostics& out) noexcept override;

  bool startSoftAp(const char* ssid, const char* password) noexcept override;
  void stopSoftAp() noexcept override;
  bool isSoftApActive() const noexcept override { return apActive_; }

  void startStaConnect(const char* ssid, const char* password) noexcept override;
  void disconnectSta() noexcept override;
  bool isStaConnected() const noexcept override;

  std::size_t scanNetworks(WifiScanEntry* outList, std::size_t maxEntries) noexcept override;
  void pollPortalHttp(PortalRequestHandler handler, void* ctx) noexcept override;

  void setPortalPort(std::uint16_t port) noexcept override;
  void log(LogLevel level, const char* msg) noexcept override;
  void yieldPlatform() noexcept override;

 private:
  static constexpr std::size_t kMaxDnsPacketBytes = 512U;
  static constexpr std::size_t kMaxPortalHttpHeadBytes = 1024U;
  static constexpr std::size_t kMaxPortalRawHttpBytes =
      kMaxPortalHttpHeadBytes + kMaxPortalRequestBodyBytes;
  static constexpr std::uint64_t kHttpClientReadTimeoutMs = 250ULL;

  void pollDnsServer() noexcept;
  void handleHttpClient(WiFiClient& client, PortalRequestHandler handler, void* ctx) noexcept;
  void writeHttpResponse(WiFiClient& client,
                         int statusCode,
                         const char* contentType,
                         bool noStore,
                         const char* redirectLocation,
                         std::string_view body) noexcept;

  WiFiUDP dnsUdp_{};
  WiFiServer httpServer_{80};
  std::uint16_t portalPort_{kDefaultPortalPort};
  bool apActive_{false};

  char httpRxBuf_[kMaxPortalRawHttpBytes + 1]{};
  PortalHttpResponse respBuf_{};
};

#elif defined(ARDUINO_ARCH_ESP8266)

class Esp8266WiFiPortalPlatform final : public IWiFiPortalPlatform {
 public:
  Esp8266WiFiPortalPlatform() noexcept = default;
  ~Esp8266WiFiPortalPlatform() noexcept override;

  Esp8266WiFiPortalPlatform(const Esp8266WiFiPortalPlatform&) = delete;
  Esp8266WiFiPortalPlatform& operator=(const Esp8266WiFiPortalPlatform&) = delete;
  Esp8266WiFiPortalPlatform(Esp8266WiFiPortalPlatform&&) = delete;
  Esp8266WiFiPortalPlatform& operator=(Esp8266WiFiPortalPlatform&&) = delete;

  std::uint64_t monotonicMs() noexcept override;
  bool getChipSuffix(char* out, std::size_t cap) noexcept override;
  void getDiagnostics(DeviceDiagnostics& out) noexcept override;

  bool startSoftAp(const char* ssid, const char* password) noexcept override;
  void stopSoftAp() noexcept override;
  bool isSoftApActive() const noexcept override { return apActive_; }

  void startStaConnect(const char* ssid, const char* password) noexcept override;
  void disconnectSta() noexcept override;
  bool isStaConnected() const noexcept override;

  std::size_t scanNetworks(WifiScanEntry* outList, std::size_t maxEntries) noexcept override;
  void pollPortalHttp(PortalRequestHandler handler, void* ctx) noexcept override;

  void setPortalPort(std::uint16_t port) noexcept override;
  void log(LogLevel level, const char* msg) noexcept override;
  void yieldPlatform() noexcept override;

 private:
  static void onHttpNotFound() noexcept;
  void dispatchActiveHttpRequest() noexcept;

  static Esp8266WiFiPortalPlatform* activeInstance_;

  DNSServer dns_{};
  ESP8266WebServer server_{80};
  std::uint16_t portalPort_{kDefaultPortalPort};
  bool apActive_{false};
  bool serverConfigured_{false};
  std::uint32_t lastMillis32_{0U};
  std::uint64_t monotonicBaseMs_{0ULL};

  PortalRequestHandler activeHandler_{nullptr};
  void* activeCtx_{nullptr};

  char reqPathBuf_[kMaxPortalPathBytes + 1]{};
  char reqBodyBuf_[kMaxPortalRequestBodyBytes + 1]{};
  PortalHttpResponse respBuf_{};
};

#endif

class ThingsLinkWiFiManager {
 public:
  using SimpleCallback = void (*)(void* ctx);

  explicit ThingsLinkWiFiManager(const char* apPrefix = "ThingsLink",
                                 const char* apPassword = nullptr) noexcept;

  ThingsLinkWiFiManager(IWiFiPortalPlatform* platform,
                        IWiFiStorage* storage,
                        const char* apPrefix = "ThingsLink",
                        const char* apPassword = nullptr) noexcept;

  ~ThingsLinkWiFiManager() noexcept;

  ThingsLinkWiFiManager(const ThingsLinkWiFiManager&) = delete;
  ThingsLinkWiFiManager& operator=(const ThingsLinkWiFiManager&) = delete;
  ThingsLinkWiFiManager(ThingsLinkWiFiManager&&) = delete;
  ThingsLinkWiFiManager& operator=(ThingsLinkWiFiManager&&) = delete;

  void linkMQTTClient(ThingsLinkMQTT* client) noexcept;
  void setPlatform(IWiFiPortalPlatform* platform) noexcept;
  void setStorage(IWiFiStorage* storage) noexcept;

  void setConfigPortalBlocking(bool blocking) noexcept { blockingPortal_ = blocking; }
  void setConfigPortalTimeout(std::uint32_t seconds) noexcept { portalTimeoutSec_ = seconds; }
  void setPortalCloseGraceMs(std::uint32_t graceMs = kDefaultPortalCloseGraceMs) noexcept {
    portalCloseGraceMs_ = (graceMs > kMaxPortalCloseGraceMs) ? kMaxPortalCloseGraceMs : graceMs;
  }
  void setConnectTimeout(std::uint32_t seconds) noexcept;
  void setMinimumSignalQuality(int quality = kDefaultMinSignalQuality) noexcept;
  void setBreakAfterConfig(bool shouldBreak) noexcept { breakAfterConfig_ = shouldBreak; }
  void setPortalPort(std::uint16_t port) noexcept;
  void enableDebuggingMessages(bool enabled) noexcept { debugEnabled_ = enabled; }

  void onApStarted(SimpleCallback cb, void* ctx = nullptr) noexcept {
    apStartedCb_ = cb;
    apStartedCtx_ = ctx;
  }
  void onSaveConfig(SimpleCallback cb, void* ctx = nullptr) noexcept {
    saveConfigCb_ = cb;
    saveConfigCtx_ = ctx;
  }
  void onConfigReset(SimpleCallback cb, void* ctx = nullptr) noexcept {
    configResetCb_ = cb;
    configResetCtx_ = ctx;
  }

  Error begin() noexcept;
  void process() noexcept;

  Error startConfigPortal() noexcept;
  void stopConfigPortal() noexcept;
  Error resetSettings() noexcept;

  // Exposed for direct host unit testing and platform HTTP dispatch.
  void handleHttpRequest(const PortalHttpRequest& req, PortalHttpResponse& resp) noexcept;

  bool isPortalActive() const noexcept { return portalActive_; }
  bool hasSavedCredentials() const noexcept { return hasSavedCredentials_; }
  std::string_view getConfigPortalSsid() const noexcept { return std::string_view(apSsid_); }
  std::string_view getSavedSsid() const noexcept { return std::string_view(savedWifi_.ssid); }
  Error getLastError() const noexcept { return lastError_; }
  PortalStaStatus staStatus() const noexcept { return portalStaStatus_; }
  std::uint32_t wifiRetryAttempts() const noexcept { return wifiRetry_.attemptCount(); }

 private:
  static void portalRequestThunk(const PortalHttpRequest& req,
                                 PortalHttpResponse& resp,
                                 void* ctx) noexcept;

  void initApConfig(const char* apPrefix, const char* apPassword) noexcept;
  void buildApSsid() noexcept;
  void logDebug(LogLevel level, const char* msg) const noexcept;
  const char* provisioningModeName() const noexcept;
  const char* staStatusName() const noexcept;
  Error resetSettingsInternal(bool startPortalAfter) noexcept;

  void handleCaptiveProbe(PortalHttpResponse& resp) noexcept;
  void handleApiInfo(PortalHttpResponse& resp) noexcept;
  void handleApiProvisioning(PortalHttpResponse& resp) noexcept;
  void handleApiWifiList(PortalHttpResponse& resp) noexcept;
  void handleApiWifiSave(const PortalHttpRequest& req, PortalHttpResponse& resp) noexcept;
  void handleApiWifiStatus(PortalHttpResponse& resp) noexcept;
  void handleApiReset(PortalHttpResponse& resp) noexcept;

#if defined(ARDUINO_ARCH_ESP32)
  Esp32WiFiPortalPlatform ownedPlatform_{};
  Esp32NvsWifiStorage ownedStorage_{};
#elif defined(ARDUINO_ARCH_ESP8266)
  Esp8266WiFiPortalPlatform ownedPlatform_{};
  Esp8266LittleFsWifiStorage ownedStorage_{};
#endif

  IWiFiPortalPlatform* platform_{nullptr};
  IWiFiStorage* storage_{nullptr};
  ThingsLinkMQTT* mqttClient_{nullptr};

  ThingsLinkWiFiRetry wifiRetry_{};
  StoredWifiCredentials savedWifi_{};
  StoredWifiCredentials scratchWifi_{};

  char apPrefix_[25]{};
  char apSsid_[kMaxWifiSsidBytes + 1]{};
  char apPassword_[kMaxWifiPasswordBytes + 1]{};

  bool blockingPortal_{false};
  bool breakAfterConfig_{false};
  bool debugEnabled_{false};
  bool apPasswordInvalid_{false};
  bool portalActive_{false};
  bool holdsProvisioningLock_{false};
  bool hasSavedCredentials_{false};
  bool portalConnectPending_{false};
  bool pendingPortalClose_{false};
  bool portalCloseScheduled_{false};
  bool saveConfigNotified_{false};

  std::uint16_t portalPort_{kDefaultPortalPort};
  std::uint32_t portalTimeoutSec_{0U};
  std::uint32_t connectTimeoutMs_{kDefaultPortalConnectTimeoutSec * 1000U};
  std::uint32_t portalCloseGraceMs_{kDefaultPortalCloseGraceMs};
  int minSignalQuality_{kDefaultMinSignalQuality};

  std::uint64_t portalStartedMs_{0ULL};
  std::uint64_t portalConnectStartMs_{0ULL};
  std::uint64_t portalCloseAtMs_{0ULL};
  PortalStaStatus portalStaStatus_{PortalStaStatus::Idle};
  Error lastError_{Error::Ok};

  SimpleCallback apStartedCb_{nullptr};
  void* apStartedCtx_{nullptr};
  SimpleCallback saveConfigCb_{nullptr};
  void* saveConfigCtx_{nullptr};
  SimpleCallback configResetCb_{nullptr};
  void* configResetCtx_{nullptr};

  // Class-member scratch buffers keep all method stack frames <= 512 bytes.
  DeviceDiagnostics diagBuf_{};
  WifiScanEntry scanBuf_[kMaxWifiScanEntries]{};
};

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_WIFI_MANAGER_H
