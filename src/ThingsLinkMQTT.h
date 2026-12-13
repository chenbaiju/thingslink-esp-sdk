#ifndef THINGSLINK_ESP_SDK_MQTT_H
#define THINGSLINK_ESP_SDK_MQTT_H

#include "ThingsLinkCertClient.h"
#include "ThingsLinkConfig.h"
#include "ThingsLinkProtocol.h"
#include "ThingsLinkStorage.h"
#include "ThingsLinkTimeSync.h"
#include "ThingsLinkTransport.h"
#include "ThingsLinkWiFiRetry.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

#if defined(ARDUINO)
#include <Arduino.h>
#if __has_include(<ArduinoJson.h>)
#include <ArduinoJson.h>
#define THINGSLINK_HAS_ARDUINO_JSON 1
#else
#define THINGSLINK_HAS_ARDUINO_JSON 0
#endif
#endif

namespace thingslink::esp {

struct PlatformHooks {
  std::uint64_t (*monotonicMs)(void* ctx){nullptr};
  bool (*fillRandom)(std::uint8_t* buf, std::size_t len, void* ctx){nullptr};
  bool (*wifiIsConnected)(void* ctx){nullptr};
  void (*wifiConnect)(const char* ssid, const char* pass, void* ctx){nullptr};
  void (*wifiDisconnect)(void* ctx){nullptr};
  void (*log)(LogLevel level, const char* msg, void* ctx){nullptr};
  bool (*deriveDeviceKey)(char* outBuf, std::size_t outCap, void* ctx){nullptr};
  void* ctx{nullptr};
};

#if defined(ARDUINO_ARCH_ESP32)
PlatformHooks defaultEsp32PlatformHooks() noexcept;
#elif defined(ARDUINO_ARCH_ESP8266)
PlatformHooks defaultEsp8266PlatformHooks() noexcept;
#endif

class ThingsLinkMQTT {
 public:
  using SimpleCallback = void (*)(void* ctx);
  using ErrorCallback = void (*)(Error error, const char* detail, void* ctx);
  using PropertySetCallback = void (*)(const PropertySetEvent& event, void* ctx);
  using CommandCallback = void (*)(const CommandEvent& event, void* ctx);
  using PropertyGetReplyCallback = void (*)(const PropertyGetReplyEvent& event, void* ctx);
  using DataCallback = void (*)(const DataMessageEvent& event, void* ctx);
  using DelayedCallback = void (*)(void* ctx);

  ThingsLinkMQTT(const char* mqttHost,
                 const char* accessToken,
                 const char* projectKey,
                 const char* deviceKey,
                 std::uint16_t mqttPort = kDefaultMqttTlsPort) noexcept;

  ThingsLinkMQTT(IMqttTransport* transport, const PlatformHooks& hooks) noexcept;

  ~ThingsLinkMQTT() noexcept;

  ThingsLinkMQTT(const ThingsLinkMQTT&) = delete;
  ThingsLinkMQTT& operator=(const ThingsLinkMQTT&) = delete;
  ThingsLinkMQTT(ThingsLinkMQTT&&) = delete;
  ThingsLinkMQTT& operator=(ThingsLinkMQTT&&) = delete;

  // C++17 prvalue static factories (in-place construction, zero copy/move).
  static ThingsLinkMQTT withProjectCertificate(
      const char* mqttHost,
      const char* apiBaseUrl,
      const char* projectKey,
      const char* deviceKey = "",
      const char* typeKey = "",
      const char* productIdentifier = "",
      std::uint16_t mqttPort = kDefaultMqttTlsPort) noexcept {
    return ThingsLinkMQTT(ProjectCertificateFactoryTag{}, mqttHost, apiBaseUrl, projectKey,
                          deviceKey, typeKey, productIdentifier, mqttPort);
  }

  static ThingsLinkMQTT withProductSecret(
      const char* mqttHost,
      const char* apiBaseUrl,
      const char* projectCode,
      const char* productKeyOrIdentifier,
      const char* productSecret,
      bool useProductIdentifier = false,
      const char* deviceKey = "",
      std::uint16_t mqttPort = kDefaultMqttTlsPort) noexcept {
    return ThingsLinkMQTT(ProductSecretFactoryTag{}, mqttHost, apiBaseUrl, projectCode,
                          productKeyOrIdentifier, productSecret, useProductIdentifier,
                          deviceKey, mqttPort);
  }

  // --- Credentials, provisioning, transport, storage, TLS, Wi-Fi, and debug configuration ---

  Error configureV2Credentials(const char* mqttHost,
                               const char* accessToken,
                               const char* projectKey,
                               const char* deviceKey,
                               std::uint16_t mqttPort = kDefaultMqttTlsPort) noexcept;

  Error configureLegacyCredentials(const char* mqttHost,
                                   const char* projectCode,
                                   const char* deviceKey,
                                   const char* accessToken,
                                   std::uint16_t mqttPort = kDefaultMqttTlsPort) noexcept;

  Error configureProjectCertificate(const char* mqttHost,
                                    const char* apiBaseUrl,
                                    const char* projectKey,
                                    const char* deviceKey = "",
                                    const char* typeKey = "",
                                    const char* productIdentifier = "",
                                    std::uint16_t mqttPort = kDefaultMqttTlsPort) noexcept;

  Error configureProductSecret(const char* mqttHost,
                               const char* apiBaseUrl,
                               const char* projectCode,
                               const char* productKeyOrIdentifier,
                               const char* productSecret,
                               bool useProductIdentifier = false,
                               const char* deviceKey = "",
                               std::uint16_t mqttPort = kDefaultMqttTlsPort) noexcept;

  Error updateCredentials(const char* accessToken,
                          const char* projectKey,
                          const char* deviceKey = nullptr) noexcept;

  Error updateLegacyCredentials(const char* projectCode,
                                const char* deviceKey,
                                const char* accessToken) noexcept;

  void clearCredentials() noexcept;
  Error clearStoredCredentials() noexcept;

  void setTransport(IMqttTransport* transport) noexcept;
  Error setTransportMode(TransportMode mode,
                         std::string_view websocketPath = kDefaultMqttWssPath) noexcept;
  Error configureMqttWssEndpoint(std::string_view wssUri) noexcept;
  void setHttpTransport(IHttpTransport* http) noexcept;
  void setCredentialStorage(ICredentialStorage* storage) noexcept;
  void setCredentialStorage(CallbackCredentialStorage::LoadFn loadFn,
                            CallbackCredentialStorage::SaveFn saveFn,
                            CallbackCredentialStorage::ClearFn clearFn,
                            void* ctx = nullptr) noexcept;
  void setPlatformHooks(const PlatformHooks& hooks) noexcept;
  void setCACert(const char* pem) noexcept;
  void allowInsecureDevelopment(bool allowInsecureTls, bool allowPlaintextTcp = false) noexcept;

  Error setWifiCredentials(const char* ssid, const char* password) noexcept;
  void setExternalWiFiManagement(bool external) noexcept;
  void enableDebuggingMessages(bool enabled) noexcept;

  // --- Lifecycle ---

  void loop() noexcept;
  void disconnect() noexcept;
  Error reconnect() noexcept;

  // --- Callbacks ---

  void onConnect(SimpleCallback cb, void* ctx = nullptr) noexcept;
  void onReady(SimpleCallback cb, void* ctx = nullptr) noexcept;
  void onDisconnect(SimpleCallback cb, void* ctx = nullptr) noexcept;
  void onTimeSynced(SimpleCallback cb, void* ctx = nullptr) noexcept;
  void onError(ErrorCallback cb, void* ctx = nullptr) noexcept;
  void onPropertySet(PropertySetCallback cb, void* ctx = nullptr) noexcept;
  void onCommand(CommandCallback cb, void* ctx = nullptr) noexcept;
  void onPropertyGetReply(PropertyGetReplyCallback cb, void* ctx = nullptr) noexcept;

  // --- Business Messaging APIs ---

  Error reportProperty(std::string_view payloadJson,
                       std::string_view modelVersion = "") noexcept;

  Error reportEvent(std::string_view eventKey,
                    std::string_view paramsJson,
                    std::string_view modelVersion) noexcept;

  Error getProperties(const std::string_view* keys = nullptr,
                      std::size_t keyCount = 0,
                      char (*outRequestId33)[33] = nullptr) noexcept;

  Error replyPropertySet(std::string_view requestId,
                         ReplyStatus status,
                         std::string_view outputJson,
                         std::string_view errorCode = "",
                         std::string_view errorMessage = "") noexcept;

  Error replyCommand(std::string_view commandId,
                     ReplyStatus status,
                     std::string_view outputJson,
                     std::string_view errorCode = "",
                     std::string_view errorMessage = "") noexcept;

  Error publishData(std::string_view streamSuffix,
                    const std::uint8_t* payload,
                    std::size_t len,
                    std::uint8_t qos = 1) noexcept;

  Error publishData(std::string_view streamSuffix,
                    std::string_view text,
                    std::uint8_t qos = 1) noexcept;

  Error subscribeData(std::string_view streamSuffix,
                      DataCallback cb,
                      void* ctx = nullptr) noexcept;

  Error unsubscribeData(std::string_view streamSuffix) noexcept;

  Error reportRuntimeLog(LogLevel level,
                         std::string_view component,
                         std::string_view message) noexcept;

  Error reportDeviceInfo(std::string_view fwVersion = "",
                         std::string_view sdkVersion = "0.1.0") noexcept;

  Error executeDelayed(std::uint64_t delayMs,
                       DelayedCallback cb,
                       void* ctx = nullptr) noexcept;

  // --- Observability Getters ---

  ConnectionState state() const noexcept { return state_; }
  ProvisioningMode provisioningMode() const noexcept { return provisioningMode_; }
  TransportMode transportMode() const noexcept { return transportMode_; }
  std::string_view websocketPath() const noexcept {
#if defined(ARDUINO_ARCH_ESP8266)
    return std::string_view("", 0);
#else
    if (transportMode_ != TransportMode::MqttWss) {
      return std::string_view("", 0);
    }
    return (mqttWsPath_[0] != '\0') ? std::string_view(mqttWsPath_)
                                    : std::string_view(kDefaultMqttWssPath);
#endif
  }
  bool isWifiConnected() const noexcept;
  bool isMqttConnected() const noexcept { return mqttConnected_; }
  bool isTimeSynced() const noexcept;
  bool isReady() const noexcept;
  bool getUtcMillis(std::uint64_t& outMs) const noexcept;
  std::string_view getDeviceKey() const noexcept {
    return (deviceKey_[0] != '\0') ? std::string_view(deviceKey_)
                                   : std::string_view(provDeviceKey_);
  }
  std::string_view getProjectCode() const noexcept {
    return (projectCode_[0] != '\0') ? std::string_view(projectCode_)
                                     : std::string_view(provProjectCode_);
  }
  std::string_view getClientId() const noexcept { return std::string_view(clientId_); }
  Error getLastError() const noexcept { return lastError_; }
  std::uint32_t getConnectionEstablishedCount() const noexcept {
    return connectionEstablishedCount_;
  }

#if defined(ARDUINO)
  template <typename S, typename = std::enable_if_t<std::is_same_v<S, String>>>
  Error reportProperty(const S& payloadJson, const String& modelVersion = String()) noexcept {
    return reportProperty(std::string_view(payloadJson.c_str(), payloadJson.length()),
                          std::string_view(modelVersion.c_str(), modelVersion.length()));
  }

  template <typename S, typename = std::enable_if_t<std::is_same_v<S, String>>>
  Error reportEvent(const S& eventKey,
                    const String& paramsJson,
                    const String& modelVersion) noexcept {
    return reportEvent(std::string_view(eventKey.c_str(), eventKey.length()),
                       std::string_view(paramsJson.c_str(), paramsJson.length()),
                       std::string_view(modelVersion.c_str(), modelVersion.length()));
  }

  template <typename S, typename = std::enable_if_t<std::is_same_v<S, String>>>
  Error publishData(const S& streamSuffix,
                    const String& text,
                    std::uint8_t qos = 1) noexcept {
    return publishData(std::string_view(streamSuffix.c_str(), streamSuffix.length()),
                       std::string_view(text.c_str(), text.length()), qos);
  }

  template <typename S, typename = std::enable_if_t<std::is_same_v<S, String>>>
  Error reportRuntimeLog(LogLevel level,
                         const S& component,
                         const String& message) noexcept {
    return reportRuntimeLog(level,
                            std::string_view(component.c_str(), component.length()),
                            std::string_view(message.c_str(), message.length()));
  }

#if THINGSLINK_HAS_ARDUINO_JSON
  template <typename JsonDocT>
  Error reportPropertyJson(const JsonDocT& doc, std::string_view modelVersion = "") noexcept {
    String serialized;
    serializeJson(doc, serialized);
    return reportProperty(std::string_view(serialized.c_str(), serialized.length()), modelVersion);
  }

  template <typename JsonDocT>
  Error reportEventJson(std::string_view eventKey,
                        const JsonDocT& paramsDoc,
                        std::string_view modelVersion) noexcept {
    String serialized;
    serializeJson(paramsDoc, serialized);
    return reportEvent(eventKey, std::string_view(serialized.c_str(), serialized.length()),
                       modelVersion);
  }
#endif
#endif

 private:
  struct ProjectCertificateFactoryTag {};
  struct ProductSecretFactoryTag {};

  ThingsLinkMQTT(ProjectCertificateFactoryTag,
                 const char* mqttHost,
                 const char* apiBaseUrl,
                 const char* projectKey,
                 const char* deviceKey,
                 const char* typeKey,
                 const char* productIdentifier,
                 std::uint16_t mqttPort) noexcept;

  ThingsLinkMQTT(ProductSecretFactoryTag,
                 const char* mqttHost,
                 const char* apiBaseUrl,
                 const char* projectCode,
                 const char* productKeyOrIdentifier,
                 const char* productSecret,
                 bool useProductIdentifier,
                 const char* deviceKey,
                 std::uint16_t mqttPort) noexcept;

  enum class AuthMode : std::uint8_t {
    None = 0,
    V2,
    Legacy
  };

  struct DedupSlot {
    bool used{false};
    bool isCommand{false};
    bool hasCachedReply{false};
    bool terminalUnbuffered{false};
    char requestId[37]{};
    char replyPayload[kDedupReplyMaxBytes + 1]{};
    std::size_t replyPayloadLen{0};
  };

  struct DataSubscription {
#if defined(ARDUINO_ARCH_ESP8266)
    static constexpr std::size_t kSuffixCap = 128;
#else
    static constexpr std::size_t kSuffixCap = kMaxTopicBytes;
#endif
    bool active{false};
    char suffix[kSuffixCap]{};
    std::size_t suffixLen{0};
    DataCallback cb{nullptr};
    void* ctx{nullptr};
  };

  struct DelayedTask {
    bool active{false};
    std::uint64_t dueMs{0};
    DelayedCallback cb{nullptr};
    void* ctx{nullptr};
  };

  static constexpr std::size_t kCoreSubCount = 4;

  static void onTransportEventThunk(const TransportEvent& event, void* ctx) noexcept;

  RoutingIdentity routing() const noexcept {
    return RoutingIdentity{std::string_view(projectCode_), std::string_view(deviceKey_)};
  }

  std::uint64_t getMonotonicMs() const noexcept;
  bool fillRandomBytes(std::uint8_t* buf, std::size_t len) const noexcept;
  void logDebug(LogLevel level, const char* msg) const noexcept;
  void logDebugWithId(LogLevel level, const char* prefix, std::string_view token) const noexcept;

  void resetCoreSubscriptions() noexcept;
  bool allCoreSubsAcked() const noexcept;
  void clearDedupRing() noexcept;
  DedupSlot* findDedupSlot(bool isCommand, std::string_view requestId) noexcept;
  DedupSlot& allocateDedupSlot(bool isCommand, std::string_view requestId) noexcept;

  void startMqttConnect(std::uint64_t nowMs) noexcept;
  void scheduleReconnect(std::uint64_t nowMs) noexcept;
  void scheduleProvisionRetry(std::uint64_t nowMs) noexcept;
  void enterProvisioningFailed(Error err, const char* detail) noexcept;
  void clearProvisioningConfig() noexcept;
  bool ensureProvisioningDeviceKey() noexcept;
  bool tryRestoreCredentialsFromStorage() noexcept;
  using ProvisionStepFn = void (*)(ThingsLinkMQTT*, std::uint64_t) noexcept;
  using StorageRestoreFn = bool (*)(ThingsLinkMQTT*) noexcept;

  static void driveHttpProvisioningThunk(ThingsLinkMQTT* self, std::uint64_t nowMs) noexcept;
  static bool tryRestoreCredentialsThunk(ThingsLinkMQTT* self) noexcept;

  void driveHttpProvisioning(std::uint64_t nowMs) noexcept;
  Error applyV2CredentialsInternal(const char* mqttHost,
                                   const char* accessToken,
                                   const char* projectKey,
                                   const char* deviceKey,
                                   std::uint16_t mqttPort) noexcept;
  Error applyLegacyCredentialsInternal(const char* mqttHost,
                                       const char* projectCode,
                                       const char* deviceKey,
                                       const char* accessToken,
                                       std::uint16_t mqttPort) noexcept;
  void handleSessionDrop(std::uint64_t nowMs, bool notifyDisconnect) noexcept;
  void handleTransportEvent(const TransportEvent& event, std::uint64_t nowMs) noexcept;
  void handleConnected(std::uint64_t nowMs) noexcept;
  void handleSubscribed(int packetId, std::uint8_t grantedQos, std::uint64_t nowMs) noexcept;
  void handleIncomingMessage(std::string_view topic,
                             const std::uint8_t* payload,
                             std::size_t payloadLen,
                             std::uint64_t nowMs) noexcept;
  bool tryDispatchDataMessage(std::string_view topic,
                              const std::uint8_t* payload,
                              std::size_t payloadLen) noexcept;
  bool trySendTimeSyncRequest(std::uint64_t nowMs) noexcept;
  void tryPromoteToReady(std::uint64_t nowMs) noexcept;
  void processDelayedTasks(std::uint64_t nowMs) noexcept;
  Error sendReplyCommon(bool isPropertySet,
                        std::string_view correlationId,
                        ReplyStatus status,
                        std::string_view outputJson,
                        std::string_view errorCode,
                        std::string_view errorMessage) noexcept;

#if defined(ARDUINO_ARCH_ESP32)
  Esp32MqttTransport ownedTransport_{};
  Esp32NvsStorage ownedNvsStorage_{};
#elif defined(ARDUINO_ARCH_ESP8266)
  Esp8266MqttTransport ownedTransport_{};
  Esp8266HttpTransport ownedHttpTransport_{};
  Esp8266LittleFsStorage ownedStorage_{};
#endif

  IMqttTransport* transport_{nullptr};
  IHttpTransport* httpTransport_{nullptr};
  ICredentialStorage* storage_{nullptr};
  ProvisionStepFn provisionStepFn_{nullptr};
  StorageRestoreFn storageRestoreFn_{nullptr};
  CallbackCredentialStorage callbackStorage_{};
  PlatformHooks hooks_{};

  ProvisioningMode provisioningMode_{ProvisioningMode::None};
  AuthMode authMode_{AuthMode::None};
  bool credentialsValid_{false};
  bool credentialsRestoredFromStorage_{false};
  bool storageRestoreChecked_{false};
  std::uint32_t provFailCount_{0};
  std::uint64_t nextProvisionAttemptMs_{0};

  char provApiBaseUrl_[kMaxEndpointUrlBytes + 1]{};
  char provProjectCode_[65]{};
  char provProjectKey_[kMaxProjectKeyBytes + 1]{};
  char provDeviceKey_[65]{};
  bool provDeviceKeyExplicit_{false};
  char provTypeKey_[65]{};
  char provProductIdentifier_[kMaxProductIdentifierBytes + 1]{};
  char provProductKey_[65]{};
  char provProductSecret_[kMaxProductSecretBytes + 1]{};
  bool provUseProductId_{false};

  char mqttHost_[kMaxHostBytes + 1]{};
  std::uint16_t mqttPort_{kDefaultMqttTlsPort};
  TransportMode transportMode_{TransportMode::MqttTls};
#if !defined(ARDUINO_ARCH_ESP8266)
  char mqttWsPath_[kMaxWebsocketPathBytes + 1]{};
#endif
  char projectCode_[65]{};
  char deviceKey_[65]{};
  char clientId_[kMaxClientIdBytes + 1]{};
  char accessToken_[kMaxAccessTokenBytes + 1]{};
  char projectKey_[kMaxProjectKeyBytes + 1]{};
  char legacyUser_[130]{};

  const char* caCertPem_{nullptr};
  bool allowInsecureTls_{false};
  bool allowPlaintextTcp_{false};
  bool debugEnabled_{false};

  bool externalWifi_{false};
  char wifiSsid_[kMaxWifiSsidBytes + 1]{};
  char wifiPass_[kMaxWifiPasswordBytes + 1]{};
  ThingsLinkWiFiRetry wifiRetry_{};

  ConnectionState state_{ConnectionState::Uninitialized};
  Error lastError_{Error::Ok};
  bool mqttConnected_{false};
  std::uint32_t connectionEstablishedCount_{0};
  std::uint32_t mqttFailCount_{0};
  std::uint64_t nextMqttAttemptMs_{0};
  std::uint64_t stateEnteredMs_{0};

  int coreSubPacketIds_[kCoreSubCount]{};
  bool coreSubAcked_[kCoreSubCount]{};

  ThingsLinkTimeSync timeSync_{};

  bool bootIdInitialized_{false};
  char bootId_[37]{};
  std::uint64_t logSequence_{0};

  DedupSlot dedupSlots_[kDedupSlots]{};
  std::size_t dedupWriteCursor_{0};

  DataSubscription dataSubs_[kMaxDataSubscriptions]{};
  DelayedTask delayedTasks_[kMaxDelayedTasks]{};

  // Member I/O and provisioning buffers avoid placing large structs on function stacks.
  ThingsLinkCertClient certClient_{};
  StoredCredentials scratchCreds_{};
  CertificateResult scratchCertResult_{};
  RegistrationResult scratchRegResult_{};
  OutboundMessage txBuf_{};
  DownlinkMessage rxBuf_{};
  char scratchTopic_[kMaxTopicBytes + 1]{};

  SimpleCallback connectCb_{nullptr};
  void* connectCtx_{nullptr};
  SimpleCallback readyCb_{nullptr};
  void* readyCtx_{nullptr};
  SimpleCallback disconnectCb_{nullptr};
  void* disconnectCtx_{nullptr};
  SimpleCallback timeSyncedCb_{nullptr};
  void* timeSyncedCtx_{nullptr};
  ErrorCallback errorCb_{nullptr};
  void* errorCtx_{nullptr};
  PropertySetCallback propSetCb_{nullptr};
  void* propSetCtx_{nullptr};
  CommandCallback cmdCb_{nullptr};
  void* cmdCtx_{nullptr};
  PropertyGetReplyCallback propGetReplyCb_{nullptr};
  void* propGetReplyCtx_{nullptr};
};

#if defined(ARDUINO_ARCH_ESP8266)
static_assert(sizeof(ThingsLinkMQTT) <= 18432,
              "ThingsLinkMQTT exceeds ESP8266 DRAM budget (18432 bytes)");
#endif

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_MQTT_H
