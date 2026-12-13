#ifndef THINGSLINK_ESP_SDK_CONFIG_H
#define THINGSLINK_ESP_SDK_CONFIG_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace thingslink::esp {

#if !defined(THINGSLINK_MAX_JSON_BYTES)
#if defined(ARDUINO_ARCH_ESP8266)
#define THINGSLINK_MAX_JSON_BYTES 2048
#else
#define THINGSLINK_MAX_JSON_BYTES 4096
#endif
#endif

inline constexpr std::size_t kMaxJsonBytes = static_cast<std::size_t>(THINGSLINK_MAX_JSON_BYTES);
static_assert(kMaxJsonBytes >= 1024 && kMaxJsonBytes <= 4096,
              "THINGSLINK_MAX_JSON_BYTES must be within [1024, 4096]");

inline constexpr std::size_t kMaxTopicBytes = 256;
inline constexpr std::size_t kMaxClientIdBytes = 140;
inline constexpr std::size_t kMaxJsonDepth = 16;
inline constexpr std::size_t kMaxEventParamDepth = 8;
inline constexpr std::size_t kMaxJsonNodes = 256;
inline constexpr std::size_t kMaxPropertyKeys = 64;
inline constexpr std::size_t kMaxEventParamKeys = 100;
inline constexpr std::size_t kMaxNestedObjectMembers = 64;
inline constexpr std::size_t kMaxNestedArrayItems = 256;

inline constexpr std::uint64_t kMinPlausibleUtcMs = 1577836800000ULL;  // 2020-01-01T00:00:00.000Z
inline constexpr std::uint64_t kMaxPlausibleUtcMs = 4102444800000ULL;  // 2100-01-01T00:00:00.000Z

inline constexpr std::uint64_t kMaxSafeJsonInteger = 9007199254740991ULL;  // 2^53 - 1
inline constexpr std::uint64_t kMaxSignedInt64 = 9223372036854775807ULL;   // 2^63 - 1
inline constexpr std::uint64_t kMaxPropertyModelVersionPart = 2147483647ULL;
inline constexpr std::uint64_t kMaxEventModelVersionPart = 65535ULL;

inline constexpr std::uint16_t kDefaultMqttTlsPort = 8883U;
inline constexpr std::uint16_t kDefaultMqttWssPort = 443U;
inline constexpr std::size_t kMaxWebsocketPathBytes = 128U;
inline constexpr const char* kDefaultMqttWssPath = "/mqtt";
inline constexpr std::uint16_t kDefaultKeepAliveSec = 60U;
inline constexpr std::uint32_t kDefaultNetworkTimeoutMs = 10000U;
inline constexpr std::uint32_t kMqttConnectTimeoutMs = 15000U;
inline constexpr std::uint32_t kSubackTimeoutMs = 10000U;

#if !defined(THINGSLINK_DEDUP_SLOTS)
#if defined(ARDUINO_ARCH_ESP8266)
#define THINGSLINK_DEDUP_SLOTS 4
#else
#define THINGSLINK_DEDUP_SLOTS 16
#endif
#endif

inline constexpr std::size_t kDedupSlots = static_cast<std::size_t>(THINGSLINK_DEDUP_SLOTS);
static_assert(kDedupSlots >= 1, "THINGSLINK_DEDUP_SLOTS must be at least 1");

inline constexpr std::size_t kDedupReplyMaxBytes = 512;

#if !defined(THINGSLINK_MAX_DATA_SUBSCRIPTIONS)
#if defined(ARDUINO_ARCH_ESP8266)
#define THINGSLINK_MAX_DATA_SUBSCRIPTIONS 4
#else
#define THINGSLINK_MAX_DATA_SUBSCRIPTIONS 8
#endif
#endif

inline constexpr std::size_t kMaxDataSubscriptions =
    static_cast<std::size_t>(THINGSLINK_MAX_DATA_SUBSCRIPTIONS);
static_assert(kMaxDataSubscriptions >= 1 && kMaxDataSubscriptions <= 32,
              "THINGSLINK_MAX_DATA_SUBSCRIPTIONS must be within [1, 32]");

#if !defined(THINGSLINK_MAX_DELAYED_TASKS)
#if defined(ARDUINO_ARCH_ESP8266)
#define THINGSLINK_MAX_DELAYED_TASKS 4
#else
#define THINGSLINK_MAX_DELAYED_TASKS 8
#endif
#endif

inline constexpr std::size_t kMaxDelayedTasks =
    static_cast<std::size_t>(THINGSLINK_MAX_DELAYED_TASKS);
static_assert(kMaxDelayedTasks >= 1 && kMaxDelayedTasks <= 32,
              "THINGSLINK_MAX_DELAYED_TASKS must be within [1, 32]");

inline constexpr std::size_t kMaxHostBytes = 128;
inline constexpr std::size_t kMaxAccessTokenBytes = 64;
inline constexpr std::size_t kMaxProjectKeyBytes = 113;
inline constexpr std::size_t kMaxWifiSsidBytes = 32;
inline constexpr std::size_t kMaxWifiPasswordBytes = 64;
inline constexpr std::size_t kMaxEndpointUrlBytes = 256;
inline constexpr std::size_t kMaxProductIdentifierBytes = 128;
inline constexpr std::size_t kMinProductSecretBytes = 32;
inline constexpr std::size_t kMaxProductSecretBytes = 512;

#if !defined(THINGSLINK_MAX_HTTP_RESPONSE_BYTES)
#if defined(ARDUINO_ARCH_ESP8266)
#define THINGSLINK_MAX_HTTP_RESPONSE_BYTES 2048
#else
#define THINGSLINK_MAX_HTTP_RESPONSE_BYTES 4096
#endif
#endif

inline constexpr std::size_t kMaxHttpResponseBytes =
    static_cast<std::size_t>(THINGSLINK_MAX_HTTP_RESPONSE_BYTES);
static_assert(kMaxHttpResponseBytes >= 1024 && kMaxHttpResponseBytes <= 4096,
              "THINGSLINK_MAX_HTTP_RESPONSE_BYTES must be within [1024, 4096]");

inline constexpr std::uint32_t kDefaultHttpTimeoutMs = 10000U;

enum class Error : std::uint8_t {
  Ok = 0,
  InvalidIdentity,
  InvalidCredentials,
  InvalidId,
  InvalidVersion,
  InvalidTopic,
  InvalidJson,
  InvalidMessage,
  ClockUntrusted,
  WrongDevice,
  UnsupportedTopic,
  TooLarge,
  BufferTooSmall,
  NotConnected,
  NotReady,
  Busy,
  Unsupported,
  TransportFailed,
  AuthRejected,
  TlsFailed,
  QueueFull,
  InvalidArgument,
  RateLimited,
  Conflict,
  StorageFailed
};

enum class ConnectionState : std::uint8_t {
  Uninitialized = 0,
  Idle,
  WifiConnecting,
  MqttConnecting,
  Subscribing,
  TimeSyncing,
  Ready,
  Reconnecting,
  AuthRejected,
  TlsFailed,
  Disconnected,
  ProvisioningCredentials,
  ProvisioningFailed
};

enum class TransportMode : std::uint8_t {
  MqttTls = 0,
  MqttWss
};

enum class ProvisioningMode : std::uint8_t {
  None = 0,
  DirectV2,
  DirectLegacy,
  ProjectCertificate,
  ProductSecret
};

enum class TransportEventType : std::uint8_t {
  Connected = 0,
  Disconnected,
  AuthRejected,
  TlsFailed,
  Subscribed,
  Published,
  Message
};

enum class ReplyStatus : std::uint8_t {
  Ack = 0,
  Success,
  Failed
};

enum class DownlinkKind : std::uint8_t {
  Command = 0,
  PropertySet,
  PropertyGetReply,
  TimeReply
};

enum class LogLevel : std::uint8_t {
  Debug = 0,
  Info,
  Warn,
  Error
};

struct RoutingIdentity {
  std::string_view projectCode;
  std::string_view deviceKey;
};

struct AuthCredentials {
  std::string_view accessToken;
  std::string_view projectKey;
};

struct OutboundMessage {
  char topic[kMaxTopicBytes + 1]{};
  char payload[kMaxJsonBytes + 1]{};
  std::size_t payloadLen{0};
  std::uint8_t qos{1};
  bool retained{false};

  void clear() noexcept {
    std::memset(topic, 0, sizeof(topic));
    std::memset(payload, 0, sizeof(payload));
    payloadLen = 0;
    qos = 1;
    retained = false;
  }
};

struct DownlinkMessage {
  DownlinkKind kind{DownlinkKind::Command};
  std::uint64_t serverTimeMs{0};
  char requestId[37]{};
  char commandKey[65]{};
  std::uint32_t attempt{0};
  char body[kMaxJsonBytes + 1]{};
  std::size_t bodyLen{0};

  void clear() noexcept {
    kind = DownlinkKind::Command;
    serverTimeMs = 0;
    std::memset(requestId, 0, sizeof(requestId));
    std::memset(commandKey, 0, sizeof(commandKey));
    attempt = 0;
    std::memset(body, 0, sizeof(body));
    bodyLen = 0;
  }
};

struct TimeEstimate {
  std::uint64_t midpointMs{0};
  std::uint64_t uncertaintyMs{0};
};

struct PropertySetEvent {
  std::string_view requestId;
  std::string_view propertiesJson;
  std::uint32_t attempt{0};
};

struct CommandEvent {
  std::string_view commandId;
  std::string_view commandKey;
  std::string_view inputJson;
  std::uint32_t attempt{0};
};

struct PropertyGetReplyEvent {
  std::string_view requestId;
  std::string_view bodyJson;
};

struct DataMessageEvent {
  std::string_view streamSuffix;
  const std::uint8_t* payload{nullptr};
  std::size_t length{0};
};

inline void secureZero(void* ptr, std::size_t len) noexcept {
  if (ptr == nullptr || len == 0) {
    return;
  }
  volatile unsigned char* bytes = static_cast<volatile unsigned char*>(ptr);
  while (len-- > 0) {
    *bytes++ = 0;
  }
}

struct StoredCredentials {
  static constexpr std::uint8_t kAuthModeV2 = 1U;
  static constexpr std::uint8_t kAuthModeLegacy = 2U;

  std::uint8_t authMode{0};
  char projectCode[65]{};
  char deviceKey[65]{};
  char accessToken[kMaxAccessTokenBytes + 1]{};
  char projectKey[kMaxProjectKeyBytes + 1]{};

  StoredCredentials() noexcept = default;
  StoredCredentials(const StoredCredentials&) noexcept = default;
  StoredCredentials& operator=(const StoredCredentials&) noexcept = default;
  ~StoredCredentials() noexcept { clear(); }

  void clear() noexcept {
    authMode = 0;
    secureZero(projectCode, sizeof(projectCode));
    secureZero(deviceKey, sizeof(deviceKey));
    secureZero(accessToken, sizeof(accessToken));
    secureZero(projectKey, sizeof(projectKey));
  }
};

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_CONFIG_H
