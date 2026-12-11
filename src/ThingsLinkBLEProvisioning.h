#ifndef THINGSLINK_ESP_SDK_BLE_PROVISIONING_H
#define THINGSLINK_ESP_SDK_BLE_PROVISIONING_H

#include "ThingsLinkConfig.h"
#include "ThingsLinkMQTT.h"
#include "ThingsLinkProvisioningLock.h"
#include "ThingsLinkWiFiManager.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

#if defined(ARDUINO_ARCH_ESP32)
#if __has_include(<sdkconfig.h>)
#include <sdkconfig.h>
#endif
#if (defined(CONFIG_BT_NIMBLE_ENABLED) || defined(CONFIG_BT_BLUEDROID_ENABLED) || \
     defined(CONFIG_NIMBLE_ENABLED) || defined(CONFIG_BLUEDROID_ENABLED)) &&      \
    __has_include(<esp_bt.h>)
#define THINGSLINK_HAS_BLE_PROVISIONING 1
#else
#define THINGSLINK_HAS_BLE_PROVISIONING 0
#endif
#else
#define THINGSLINK_HAS_BLE_PROVISIONING 0
#endif

#if THINGSLINK_HAS_BLE_PROVISIONING
#include <esp_err.h>
#include <esp_event.h>
#include <esp_idf_version.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <protocomm.h>
#if __has_include(<esp32-hal-alloc-ble-mem.h>)
#include <soc/soc_caps.h>
#if defined(CONFIG_BT_CONTROLLER_ENABLED) && defined(CONFIG_SOC_BLE_SUPPORTED)
extern "C" {
extern bool _bleLibraryInUse;
}
#define THINGSLINK_ESP32_HAS_BLE_MEM_FLAG 1
#else
#define THINGSLINK_ESP32_HAS_BLE_MEM_FLAG 0
#endif
#else
#define THINGSLINK_ESP32_HAS_BLE_MEM_FLAG 0
#endif
#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
#include <network_provisioning/manager.h>
#include <network_provisioning/scheme_ble.h>
#else
#include <wifi_provisioning/manager.h>
#include <wifi_provisioning/scheme_ble.h>
#endif
#endif

namespace thingslink::esp {

inline constexpr bool kBleSupported = (THINGSLINK_HAS_BLE_PROVISIONING == 1);

inline constexpr std::size_t kMinBlePopBytes = 8U;
inline constexpr std::size_t kMaxBlePopBytes = 64U;
inline constexpr std::size_t kMaxBleServiceNameBytes = 16U;
inline constexpr std::size_t kMaxBleDeviceInfoReqBytes = 64U;
inline constexpr std::size_t kMaxBleDeviceInfoRespBytes = 256U;
inline constexpr std::size_t kMaxBleClaimReqBytes = 512U;
inline constexpr std::size_t kMaxBleClaimRespBytes = 128U;

inline constexpr std::uint32_t kDefaultBleTimeoutSec = 180U;
inline constexpr std::uint32_t kMinBleTimeoutSec = 30U;
inline constexpr std::uint32_t kMaxBleTimeoutSec = 1800U;

inline constexpr const char* kBleEndpointDeviceInfo = "tc-device-info";
inline constexpr const char* kBleEndpointClaimContext = "tc-claim-context";

// ThingsLink 128-bit GATT Service UUID: 746c0001-9c4e-4b3a-a821-010000000001
inline constexpr std::uint8_t kDefaultBleServiceUuid[16] = {
    0x74U, 0x6cU, 0x00U, 0x01U, 0x9cU, 0x4eU, 0x4bU, 0x3aU,
    0xa8U, 0x21U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U,
};

// Security 0 (plaintext) is intentionally omitted and prohibited by specification.
enum class BleSecurityMode : std::uint8_t {
  Security1 = 1,
  Security2 = 2
};

enum class BleMemoryPolicy : std::uint8_t {
  KeepReusable = 0,
  ReleaseBtMemoryOnSuccess = 1
};

enum class BleProvisioningState : std::uint8_t {
  Idle = 0,
  Advertising,
  ConnectingWifi,
  Provisioned,
  Failed,
  Stopped
};

struct BleDeviceInfoView {
  std::string_view deviceKey;
  std::string_view instanceId;
  std::string_view chipFamily;
  std::string_view provisioningMode;
};

struct BleClaimContext {
  char schemaVersion[16]{};
  char claimToken[129]{};
  char projectCode[65]{};
  char bindingNonce[65]{};
  bool hasExpiresAtMs{false};
  std::uint64_t expiresAtMs{0ULL};

  BleClaimContext() noexcept = default;
  BleClaimContext(const BleClaimContext&) noexcept = default;
  BleClaimContext& operator=(const BleClaimContext&) noexcept = default;
  ~BleClaimContext() noexcept { clear(); }

  void clear() noexcept {
    secureZero(schemaVersion, sizeof(schemaVersion));
    secureZero(claimToken, sizeof(claimToken));
    secureZero(projectCode, sizeof(projectCode));
    secureZero(bindingNonce, sizeof(bindingNonce));
    hasExpiresAtMs = false;
    expiresAtMs = 0ULL;
  }
};

struct BleProvisioningConfig {
  const char* pop{nullptr};
  const char* serviceNamePrefix{"TL"};
  std::uint32_t timeoutSec{kDefaultBleTimeoutSec};
  BleSecurityMode security{BleSecurityMode::Security1};
  BleMemoryPolicy memoryPolicy{BleMemoryPolicy::KeepReusable};
};

// Pure C++17 validators and encrypted custom endpoint handlers (zero heap, host-testable).

bool validateBlePop(std::string_view pop) noexcept;

bool isValidBleServiceUuid(const std::uint8_t uuid[16]) noexcept;

void bleUuidBigEndianToLittleEndian(const std::uint8_t bigEndian[16],
                                    std::uint8_t outLittleEndian[16]) noexcept;

Error buildBleServiceName(std::string_view prefix,
                          std::string_view instanceId6,
                          char* out,
                          std::size_t outCap) noexcept;

bool handleBleDeviceInfoRequest(std::string_view reqBody,
                                const BleDeviceInfoView& info,
                                char* outJson,
                                std::size_t outCap,
                                std::size_t& outLen) noexcept;

bool handleBleClaimContextRequest(std::string_view reqBody,
                                  std::string_view expectedProjectCode,
                                  BleClaimContext& outCtx,
                                  char* outJson,
                                  std::size_t outCap,
                                  std::size_t& outLen) noexcept;

enum class BlePlatformEventType : std::uint8_t {
  Started = 0,
  WifiCredRecv,
  WifiCredSuccess,
  WifiCredFail,
  ClaimContextReceived,
  Ended
};

struct BlePlatformEvent {
  BlePlatformEventType type{BlePlatformEventType::Ended};
  int reasonCode{0};
  bool btMemoryReleased{false};
  StoredWifiCredentials wifiCreds{};
  BleClaimContext claim{};

  BlePlatformEvent() noexcept = default;
  BlePlatformEvent(const BlePlatformEvent&) noexcept = default;
  BlePlatformEvent& operator=(const BlePlatformEvent&) noexcept = default;
  ~BlePlatformEvent() noexcept { clear(); }

  void clear() noexcept {
    type = BlePlatformEventType::Ended;
    reasonCode = 0;
    btMemoryReleased = false;
    wifiCreds.clear();
    claim.clear();
  }
};

struct BleEndpointHooks {
  void (*onDeviceInfo)(std::string_view reqBody,
                       char* outJson,
                       std::size_t outCap,
                       std::size_t& outLen,
                       void* ctx) noexcept {nullptr};
  void (*onClaimContext)(std::string_view reqBody,
                         BleClaimContext& outClaim,
                         bool& outAccepted,
                         char* outJson,
                         std::size_t outCap,
                         std::size_t& outLen,
                         void* ctx) noexcept {nullptr};
  void* ctx{nullptr};
};

class IBleProvisioningPlatform {
 public:
  virtual ~IBleProvisioningPlatform() noexcept = default;

  virtual bool isSupported() const noexcept = 0;
  virtual std::uint64_t monotonicMs() noexcept = 0;
  virtual bool getInstanceId(char* out, std::size_t cap) noexcept = 0;
  virtual const char* getChipFamily() const noexcept = 0;

  virtual Error startBleProvisioning(const char* serviceName,
                                     const char* pop,
                                     const std::uint8_t uuid128[16],
                                     BleMemoryPolicy memoryPolicy,
                                     const BleEndpointHooks& hooks) noexcept = 0;

  virtual void stopBleProvisioning() noexcept = 0;
  virtual bool pollEvent(BlePlatformEvent& outEvent) noexcept = 0;
  virtual Error resetWifiStateOnFailure() noexcept = 0;
  virtual Error resetProvisionedWifi() noexcept = 0;

  virtual bool releaseBtMemory() noexcept { return false; }
  virtual bool wasBtMemoryReleased() const noexcept { return false; }
  virtual void log(LogLevel level, const char* msg) noexcept {
    (void)level;
    (void)msg;
  }
};

#if defined(ARDUINO_ARCH_ESP32)

class Esp32BleProvisioningPlatform final : public IBleProvisioningPlatform {
 public:
  Esp32BleProvisioningPlatform() noexcept = default;
  ~Esp32BleProvisioningPlatform() noexcept override;

  Esp32BleProvisioningPlatform(const Esp32BleProvisioningPlatform&) = delete;
  Esp32BleProvisioningPlatform& operator=(const Esp32BleProvisioningPlatform&) = delete;
  Esp32BleProvisioningPlatform(Esp32BleProvisioningPlatform&&) = delete;
  Esp32BleProvisioningPlatform& operator=(Esp32BleProvisioningPlatform&&) = delete;

  bool isSupported() const noexcept override;
  std::uint64_t monotonicMs() noexcept override;
  bool getInstanceId(char* out, std::size_t cap) noexcept override;
  const char* getChipFamily() const noexcept override;

  Error startBleProvisioning(const char* serviceName,
                             const char* pop,
                             const std::uint8_t uuid128[16],
                             BleMemoryPolicy memoryPolicy,
                             const BleEndpointHooks& hooks) noexcept override;

  void stopBleProvisioning() noexcept override;
  bool pollEvent(BlePlatformEvent& outEvent) noexcept override;
  Error resetWifiStateOnFailure() noexcept override;
  Error resetProvisionedWifi() noexcept override;
  bool releaseBtMemory() noexcept override;
  bool wasBtMemoryReleased() const noexcept override { return btMemoryReleased_; }
  void log(LogLevel level, const char* msg) noexcept override;

 private:
#if THINGSLINK_HAS_BLE_PROVISIONING
  static constexpr std::size_t kEventQueueSlots = 4U;

#if defined(ESP_IDF_VERSION) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  static void provAppEventCb(void* userData,
                             network_prov_cb_event_t event,
                             void* eventData) noexcept;
#else
  static void provAppEventCb(void* userData,
                             wifi_prov_cb_event_t event,
                             void* eventData) noexcept;
#endif

  static void provEndEventHandler(void* arg,
                                  esp_event_base_t eventBase,
                                  std::int32_t eventId,
                                  void* eventData) noexcept;

  static esp_err_t deviceInfoEndpointHandler(std::uint32_t sessionId,
                                             const std::uint8_t* inbuf,
                                             ssize_t inlen,
                                             std::uint8_t** outbuf,
                                             ssize_t* outlen,
                                             void* privData) noexcept;

  static esp_err_t claimContextEndpointHandler(std::uint32_t sessionId,
                                               const std::uint8_t* inbuf,
                                               ssize_t inlen,
                                               std::uint8_t** outbuf,
                                               ssize_t* outlen,
                                               void* privData) noexcept;

  bool ensureMutex() noexcept;
  BlePlatformEvent* reserveEventSlotLocked() noexcept;
  void commitEventSlotLocked() noexcept;
  void clearQueueLocked() noexcept;
  void handleProvEvent(int event, void* eventData) noexcept;
  void handleProvEndEvent() noexcept;
  void unregisterProvEndHandler() noexcept;

  SemaphoreHandle_t mutex_{nullptr};
  SemaphoreHandle_t deinitSem_{nullptr};
  esp_event_handler_instance_t provEventHandle_{nullptr};
  bool mgrInitialized_{false};
  bool active_{false};
  bool endSignaled_{false};
  bool sawDeinitCb_{false};
  BleEndpointHooks hooks_{};
  std::uint8_t uuidBuf_[16]{};

  BlePlatformEvent eventQueue_[kEventQueueSlots]{};
  std::size_t queueHead_{0U};
  std::size_t queueCount_{0U};
  BleClaimContext epScratchClaim_{};
  char epRespBuf_[kMaxBleDeviceInfoRespBytes + 1]{};
#endif

  bool btMemoryReleased_{false};
};

#endif  // defined(ARDUINO_ARCH_ESP32)

class ThingsLinkBLEProvisioning;

#if THINGSLINK_HAS_BLE_PROVISIONING && defined(THINGSLINK_ESP32_HAS_BLE_MEM_FLAG) && \
    THINGSLINK_ESP32_HAS_BLE_MEM_FLAG
namespace detail {
// On-demand .init_array hook: instantiated ONLY in translation units that construct
// ThingsLinkBLEProvisioning (global or local), running before app_main()/initArduino() to set
// _bleLibraryInUse = true while leaving non-BLE sketches with zero .init_array bloat even when
// Arduino links library .cpp.o files directly (without dot_a_linkage=true).
template <typename Tag>
struct BleMemoryRetentionHook {
  static bool retain() noexcept {
    _bleLibraryInUse = true;
    return true;
  }
  static const bool kRetained;
};

template <typename Tag>
const bool BleMemoryRetentionHook<Tag>::kRetained = BleMemoryRetentionHook<Tag>::retain();
}  // namespace detail
#endif

class ThingsLinkBLEProvisioning {
 public:
  using StateCallback = void (*)(BleProvisioningState state, void* ctx);
  using ClaimContextCallback = void (*)(const BleClaimContext& claim, void* ctx);
  using WifiProvisionedCallback = void (*)(std::string_view ssid, void* ctx);
  using ErrorCallback = void (*)(Error err, const char* detail, void* ctx);

  template <typename Tag = ThingsLinkBLEProvisioning>
  inline ThingsLinkBLEProvisioning() noexcept {
#if THINGSLINK_HAS_BLE_PROVISIONING && defined(THINGSLINK_ESP32_HAS_BLE_MEM_FLAG) && \
    THINGSLINK_ESP32_HAS_BLE_MEM_FLAG
    initDefaultMembers(&detail::BleMemoryRetentionHook<Tag>::kRetained);
#else
    initDefaultMembers(nullptr);
#endif
  }
  template <typename Tag = ThingsLinkBLEProvisioning>
  inline ThingsLinkBLEProvisioning(IBleProvisioningPlatform* platform,
                                   IWiFiStorage* storage) noexcept {
#if THINGSLINK_HAS_BLE_PROVISIONING && defined(THINGSLINK_ESP32_HAS_BLE_MEM_FLAG) && \
    THINGSLINK_ESP32_HAS_BLE_MEM_FLAG
    initCustomMembers(platform, storage, &detail::BleMemoryRetentionHook<Tag>::kRetained);
#else
    initCustomMembers(platform, storage, nullptr);
#endif
  }
  ~ThingsLinkBLEProvisioning() noexcept;

  ThingsLinkBLEProvisioning(const ThingsLinkBLEProvisioning&) = delete;
  ThingsLinkBLEProvisioning& operator=(const ThingsLinkBLEProvisioning&) = delete;
  ThingsLinkBLEProvisioning(ThingsLinkBLEProvisioning&&) = delete;
  ThingsLinkBLEProvisioning& operator=(ThingsLinkBLEProvisioning&&) = delete;

  void linkMQTTClient(ThingsLinkMQTT* client) noexcept { mqttClient_ = client; }
  void setPlatform(IBleProvisioningPlatform* platform) noexcept { platform_ = platform; }
  void setStorage(IWiFiStorage* storage) noexcept { storage_ = storage; }
  Error setServiceUuid(const std::uint8_t uuid[16]) noexcept;
  void enableDebuggingMessages(bool enabled) noexcept { debugEnabled_ = enabled; }

  void onStateChanged(StateCallback cb, void* ctx = nullptr) noexcept {
    stateCb_ = cb;
    stateCtx_ = ctx;
  }
  void onClaimContext(ClaimContextCallback cb, void* ctx = nullptr) noexcept {
    claimCb_ = cb;
    claimCtx_ = ctx;
  }
  void onWifiProvisioned(WifiProvisionedCallback cb, void* ctx = nullptr) noexcept {
    wifiProvCb_ = cb;
    wifiProvCtx_ = ctx;
  }
  void onError(ErrorCallback cb, void* ctx = nullptr) noexcept {
    errorCb_ = cb;
    errorCtx_ = ctx;
  }

  Error start(const BleProvisioningConfig& config) noexcept;
  void process() noexcept;
  void stop() noexcept;
  Error resetProvisionedCredentials() noexcept;

  static constexpr bool isCompileTimeSupported() noexcept { return kBleSupported; }
  bool isSupported() const noexcept {
    return platform_ != nullptr && platform_->isSupported();
  }
  bool isActive() const noexcept { return active_; }
  bool isBtMemoryReleased() const noexcept { return btMemoryReleased_; }
  BleProvisioningState state() const noexcept { return state_; }
  Error getLastError() const noexcept { return lastError_; }
  std::string_view getServiceName() const noexcept { return std::string_view(serviceName_); }
  std::string_view getInstanceId() const noexcept { return std::string_view(instanceId_); }

 private:
  static void onDeviceInfoEndpointThunk(std::string_view reqBody,
                                        char* outJson,
                                        std::size_t outCap,
                                        std::size_t& outLen,
                                        void* ctx) noexcept;

  static void onClaimContextEndpointThunk(std::string_view reqBody,
                                          BleClaimContext& outClaim,
                                          bool& outAccepted,
                                          char* outJson,
                                          std::size_t outCap,
                                          std::size_t& outLen,
                                          void* ctx) noexcept;

  void initDefaultMembers(const void* retainToken) noexcept;
  void initCustomMembers(IBleProvisioningPlatform* platform,
                         IWiFiStorage* storage,
                         const void* retainToken) noexcept;
  void transitionState(BleProvisioningState next) noexcept;
  void emitError(Error err, const char* detail) noexcept;
  void logDebug(LogLevel level, const char* msg) const noexcept;
  void snapshotPublicInfo() noexcept;
  void handlePlatformEvent() noexcept;
  void finishSessionCleanup(bool preserveProvisionedState) noexcept;

#if defined(ARDUINO_ARCH_ESP32)
  Esp32BleProvisioningPlatform ownedPlatform_{};
  Esp32NvsWifiStorage ownedStorage_{};
#endif

  IBleProvisioningPlatform* platform_{nullptr};
  IWiFiStorage* storage_{nullptr};
  ThingsLinkMQTT* mqttClient_{nullptr};

  std::uint8_t serviceUuid_[16]{};
  char serviceName_[kMaxBleServiceNameBytes + 1]{};
  char instanceId_[7]{};
  char activePop_[kMaxBlePopBytes + 1]{};

  // Immutable public snapshots captured at start() for race-free endpoint responses.
  char snapDeviceKey_[65]{};
  char snapProjectCode_[65]{};
  char snapChipFamily_[24]{};
  char snapProvMode_[24]{};

  BleMemoryPolicy memoryPolicy_{BleMemoryPolicy::KeepReusable};
  BleProvisioningState state_{BleProvisioningState::Idle};
  Error lastError_{Error::Ok};
  bool debugEnabled_{false};
  bool active_{false};
  bool holdsProvisioningLock_{false};
  bool btMemoryReleased_{false};
  std::uint64_t startedMs_{0ULL};
  std::uint64_t timeoutMs_{static_cast<std::uint64_t>(kDefaultBleTimeoutSec) * 1000ULL};

  StoredWifiCredentials pendingWifi_{};
  BlePlatformEvent eventBuf_{};

  StateCallback stateCb_{nullptr};
  void* stateCtx_{nullptr};
  ClaimContextCallback claimCb_{nullptr};
  void* claimCtx_{nullptr};
  WifiProvisionedCallback wifiProvCb_{nullptr};
  void* wifiProvCtx_{nullptr};
  ErrorCallback errorCb_{nullptr};
  void* errorCtx_{nullptr};
};

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_BLE_PROVISIONING_H
