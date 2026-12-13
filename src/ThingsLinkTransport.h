#ifndef THINGSLINK_ESP_SDK_TRANSPORT_H
#define THINGSLINK_ESP_SDK_TRANSPORT_H

#include "ThingsLinkConfig.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

#if defined(ARDUINO_ARCH_ESP32)
#include <esp_idf_version.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <mqtt_client.h>
#elif defined(ARDUINO_ARCH_ESP8266)
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecureBearSSL.h>
#endif

namespace thingslink::esp {

struct MqttConnectConfig {
  const char* host{nullptr};
  std::uint16_t port{kDefaultMqttTlsPort};
  const char* clientId{nullptr};
  const char* username{nullptr};
  const char* password{nullptr};
  bool useTls{true};
  bool allowInsecureSkipVerify{false};
  const char* caCertPem{nullptr};
  std::uint16_t keepAliveSec{kDefaultKeepAliveSec};
  std::uint32_t networkTimeoutMs{kDefaultNetworkTimeoutMs};
  bool cleanSession{true};
  TransportMode transportMode{TransportMode::MqttTls};
  const char* websocketPath{nullptr};
};

struct ParsedMqttWssEndpoint {
  char host[kMaxHostBytes + 1]{};
  std::uint16_t port{kDefaultMqttWssPort};
  char path[kMaxWebsocketPathBytes + 1]{};

  void clear() noexcept {
    std::memset(host, 0, sizeof(host));
    port = kDefaultMqttWssPort;
    std::memset(path, 0, sizeof(path));
  }
};

struct TransportEvent {
  TransportEventType type{TransportEventType::Disconnected};
  int packetId{0};
  std::uint8_t grantedQos{0};
  int nativeCode{0};
  std::string_view topic;
  const std::uint8_t* payload{nullptr};
  std::size_t payloadLen{0};
};

using TransportEventCallback = void (*)(const TransportEvent& event, void* ctx);

class IMqttTransport {
 public:
  virtual ~IMqttTransport() noexcept = default;

  virtual Error connect(const MqttConnectConfig& cfg) noexcept = 0;
  virtual void disconnect() noexcept = 0;
  virtual bool isConnected() const noexcept = 0;

  virtual Error publish(std::string_view topic,
                        const std::uint8_t* payload,
                        std::size_t len,
                        std::uint8_t qos,
                        bool retained,
                        int* outPacketId = nullptr) noexcept = 0;

  virtual Error subscribe(std::string_view topic,
                          std::uint8_t qos,
                          int* outPacketId = nullptr) noexcept = 0;

  virtual Error unsubscribe(std::string_view topic,
                            int* outPacketId = nullptr) noexcept = 0;

  virtual void poll(TransportEventCallback cb, void* ctx) noexcept = 0;
};

// Pure C++17 byte stream abstraction shared by StreamMqttTransport and StreamHttpTransport.
class IByteStream {
 public:
  virtual ~IByteStream() noexcept = default;

  virtual Error connect(const char* host,
                        std::uint16_t port,
                        bool useTls,
                        const char* caCertPem,
                        bool allowInsecureSkipVerify,
                        std::uint32_t timeoutMs) noexcept = 0;

  virtual void close() noexcept = 0;
  virtual bool isConnected() const noexcept = 0;
  virtual bool writeAll(const std::uint8_t* data, std::size_t len) noexcept = 0;

  // Returns >= 0 bytes read (0 if no bytes currently buffered), or < 0 on stream error / EOF.
  virtual std::ptrdiff_t readAvailable(std::uint8_t* outBuf, std::size_t maxLen) noexcept = 0;

  virtual std::uint64_t monotonicMs() noexcept = 0;
};

// Shared pure C++17 connect config validator, error classifiers, and fragment reassembler.
enum class EspMqttErrorKind : std::uint8_t {
  Other = 0,
  ConnectionRefused,
  TcpTransport
};

struct EspMqttErrorInfo {
  EspMqttErrorKind errorKind{EspMqttErrorKind::Other};
  bool useTls{true};
  int connectReturnCode{0};
  int espTlsLastEspErr{0};
  int espTlsStackErr{0};
  int espTlsCertVerifyFlags{0};
  int espTransportSockErrno{0};
};

struct ClassifiedTransportError {
  TransportEventType eventType{TransportEventType::Disconnected};
  int nativeCode{0};
};

inline constexpr int kMqttConnRefuseBadUsername = 4;
inline constexpr int kMqttConnRefuseNotAuthorized = 5;
inline constexpr int kMbedtlsErrX509CertVerifyFailed = -0x2700;
inline constexpr int kMbedtlsErrX509InvalidFormat = -0x2180;
inline constexpr int kEspErrMbedtlsCertPartlyOk = 0x8010;
inline constexpr int kEspErrMbedtlsX509CrtParseFailed = 0x8015;

bool isValidMqttWebsocketPath(std::string_view path) noexcept;
Error parseMqttWssUri(std::string_view uri, ParsedMqttWssEndpoint& out) noexcept;
Error validateMqttConnectConfig(const MqttConnectConfig& cfg) noexcept;
ClassifiedTransportError classifyEspMqttError(const EspMqttErrorInfo& info) noexcept;
bool isBearSslCertVerifyError(int bearSslErr) noexcept;

class MqttFragmentAssembler {
 public:
  enum class Result : std::uint8_t {
    Incomplete = 0,
    Complete,
    Rejected
  };

  void reset() noexcept;

  Result pushFragment(int packetId,
                      std::string_view topic,
                      const std::uint8_t* data,
                      std::size_t dataLen,
                      std::size_t offset,
                      std::size_t totalLen) noexcept;

  bool isActive() const noexcept { return active_; }
  std::string_view topic() const noexcept { return std::string_view(topic_, topicLen_); }
  const std::uint8_t* payload() const noexcept { return payload_; }
  std::size_t payloadLen() const noexcept { return totalLen_; }

 private:
  bool active_{false};
  int packetId_{0};
  std::size_t totalLen_{0};
  std::size_t receivedLen_{0};
  char topic_[kMaxTopicBytes + 1]{};
  std::size_t topicLen_{0};
  std::uint8_t payload_[kMaxJsonBytes]{};
};

// Pure C++17 zero-heap MQTT 3.1.1 QoS 0/1 transport engine over IByteStream.
class StreamMqttTransport final : public IMqttTransport {
 public:
  explicit StreamMqttTransport(IByteStream* stream = nullptr) noexcept : stream_(stream) {}
  ~StreamMqttTransport() noexcept override { disconnect(); }

  StreamMqttTransport(const StreamMqttTransport&) = delete;
  StreamMqttTransport& operator=(const StreamMqttTransport&) = delete;
  StreamMqttTransport(StreamMqttTransport&&) = delete;
  StreamMqttTransport& operator=(StreamMqttTransport&&) = delete;

  void setStream(IByteStream* stream) noexcept { stream_ = stream; }

  Error connect(const MqttConnectConfig& cfg) noexcept override;
  void disconnect() noexcept override;
  bool isConnected() const noexcept override { return connected_; }

  Error publish(std::string_view topic,
                const std::uint8_t* payload,
                std::size_t len,
                std::uint8_t qos,
                bool retained,
                int* outPacketId = nullptr) noexcept override;

  Error subscribe(std::string_view topic,
                  std::uint8_t qos,
                  int* outPacketId = nullptr) noexcept override;

  Error unsubscribe(std::string_view topic,
                    int* outPacketId = nullptr) noexcept override;

  void poll(TransportEventCallback cb, void* ctx) noexcept override;

 private:
  static constexpr std::size_t kMaxRxPacketBytes = kMaxJsonBytes + kMaxTopicBytes + 16U;

  enum class RxState : std::uint8_t {
    FixedHeader = 0,
    RemainingLength,
    Payload
  };

  std::uint16_t allocatePacketId() noexcept;
  void resetRxState() noexcept;
  void failAndEmitDisconnect(TransportEventCallback cb, void* ctx, int nativeCode = 0) noexcept;
  bool handleCompletePacket(TransportEventCallback cb,
                            void* ctx,
                            std::uint64_t nowMs) noexcept;

  IByteStream* stream_{nullptr};
  bool connected_{false};
  bool awaitingConnack_{false};
  bool cleanSession_{true};
  bool pingOutstanding_{false};
  bool pendingDisconnect_{false};
  std::uint16_t nextPacketId_{1U};

  std::uint64_t keepAliveMs_{static_cast<std::uint64_t>(kDefaultKeepAliveSec) * 1000ULL};
  std::uint32_t networkTimeoutMs_{kDefaultNetworkTimeoutMs};
  std::uint64_t connectStartedMs_{0ULL};
  std::uint64_t lastTxMs_{0ULL};
  std::uint64_t lastRxMs_{0ULL};
  std::uint64_t pingSentMs_{0ULL};

  RxState rxState_{RxState::FixedHeader};
  std::uint8_t rxFixedHeader_{0U};
  std::uint32_t rxRemLen_{0U};
  std::uint8_t rxRemLenShift_{0U};
  std::uint8_t rxRemLenBytes_{0U};
  std::size_t rxPayloadRead_{0U};
  std::uint8_t rxBuf_[kMaxRxPacketBytes]{};
};

#if defined(ARDUINO_ARCH_ESP32)

class Esp32MqttTransport final : public IMqttTransport {
 public:
  Esp32MqttTransport() noexcept = default;
  ~Esp32MqttTransport() noexcept override;

  Esp32MqttTransport(const Esp32MqttTransport&) = delete;
  Esp32MqttTransport& operator=(const Esp32MqttTransport&) = delete;
  Esp32MqttTransport(Esp32MqttTransport&&) = delete;
  Esp32MqttTransport& operator=(Esp32MqttTransport&&) = delete;

  Error connect(const MqttConnectConfig& cfg) noexcept override;
  void disconnect() noexcept override;
  bool isConnected() const noexcept override;

  Error publish(std::string_view topic,
                const std::uint8_t* payload,
                std::size_t len,
                std::uint8_t qos,
                bool retained,
                int* outPacketId = nullptr) noexcept override;

  Error subscribe(std::string_view topic,
                  std::uint8_t qos,
                  int* outPacketId = nullptr) noexcept override;

  Error unsubscribe(std::string_view topic,
                    int* outPacketId = nullptr) noexcept override;

  void poll(TransportEventCallback cb, void* ctx) noexcept override;

 private:
  static constexpr std::size_t kEventQueueSlots = 16;
  static constexpr std::size_t kMessagePoolSlots = 3;

  struct QueuedEvent {
    TransportEventType type{TransportEventType::Disconnected};
    int packetId{0};
    std::uint8_t grantedQos{0};
    int nativeCode{0};
    std::int8_t msgPoolIndex{-1};
  };

  struct MessageBuffer {
    bool inUse{false};
    char topic[kMaxTopicBytes + 1]{};
    std::size_t topicLen{0};
    std::uint8_t payload[kMaxJsonBytes]{};
    std::size_t payloadLen{0};
  };

  static void mqttEventHandler(void* handlerArgs,
                               esp_event_base_t base,
                               std::int32_t eventId,
                               void* eventData) noexcept;

  void handleMqttEvent(std::int32_t eventId, const esp_mqtt_event_t* event) noexcept;
  bool enqueueLocked(const QueuedEvent& ev) noexcept;
  void enqueueTerminalLocked(const QueuedEvent& ev) noexcept;
  void clearQueuesLocked() noexcept;
  void clearTempCredentials() noexcept;

  esp_mqtt_client_handle_t client_{nullptr};
  SemaphoreHandle_t mutex_{nullptr};
  bool connected_{false};
  bool useTls_{true};

  char hostBuf_[kMaxHostBytes + 1]{};
  char wsPathBuf_[kMaxWebsocketPathBytes + 1]{};
  char clientIdBuf_[kMaxClientIdBytes + 1]{};
  char usernameBuf_[kMaxAccessTokenBytes + 66]{};
  char passwordBuf_[kMaxProjectKeyBytes + 1]{};
  char txTopicBuf_[kMaxTopicBytes + 1]{};

  MqttFragmentAssembler assembler_{};
  QueuedEvent eventQueue_[kEventQueueSlots]{};
  std::size_t queueHead_{0};
  std::size_t queueCount_{0};
  MessageBuffer msgPool_[kMessagePoolSlots]{};
  MessageBuffer dispatchMsg_{};
};

#elif defined(ARDUINO_ARCH_ESP8266)

class Esp8266ByteStream final : public IByteStream {
 public:
  Esp8266ByteStream() noexcept = default;
  ~Esp8266ByteStream() noexcept override { close(); }

  Esp8266ByteStream(const Esp8266ByteStream&) = delete;
  Esp8266ByteStream& operator=(const Esp8266ByteStream&) = delete;
  Esp8266ByteStream(Esp8266ByteStream&&) = delete;
  Esp8266ByteStream& operator=(Esp8266ByteStream&&) = delete;

  Error connect(const char* host,
                std::uint16_t port,
                bool useTls,
                const char* caCertPem,
                bool allowInsecureSkipVerify,
                std::uint32_t timeoutMs) noexcept override;

  void close() noexcept override;
  bool isConnected() const noexcept override;
  bool writeAll(const std::uint8_t* data, std::size_t len) noexcept override;
  std::ptrdiff_t readAvailable(std::uint8_t* outBuf, std::size_t maxLen) noexcept override;
  std::uint64_t monotonicMs() noexcept override;

 private:
#if !defined(THINGSLINK_ESP8266_BEARSSL_RX_BYTES)
#define THINGSLINK_ESP8266_BEARSSL_RX_BYTES 2048
#endif
#if !defined(THINGSLINK_ESP8266_BEARSSL_TX_BYTES)
#define THINGSLINK_ESP8266_BEARSSL_TX_BYTES 1024
#endif

  static constexpr int kBearSslRxBufBytes =
      static_cast<int>(THINGSLINK_ESP8266_BEARSSL_RX_BYTES);
  static constexpr int kBearSslTxBufBytes =
      static_cast<int>(THINGSLINK_ESP8266_BEARSSL_TX_BYTES);
  static_assert(kBearSslRxBufBytes >= 512 && kBearSslRxBufBytes <= 16384,
                "THINGSLINK_ESP8266_BEARSSL_RX_BYTES must be within [512, 16384]");
  static_assert(kBearSslTxBufBytes >= 512 && kBearSslTxBufBytes <= 16384,
                "THINGSLINK_ESP8266_BEARSSL_TX_BYTES must be within [512, 16384]");

  mutable WiFiClient plainClient_{};
  mutable BearSSL::WiFiClientSecure tlsClient_{};
  BearSSL::X509List caCert_{};
  bool usingTls_{false};
  bool connected_{false};
  std::uint32_t lastMillis32_{0U};
  std::uint64_t monotonicBaseMs_{0ULL};
};

class Esp8266MqttTransport final : public IMqttTransport {
 public:
  Esp8266MqttTransport() noexcept : engine_(&stream_) {}
  ~Esp8266MqttTransport() noexcept override { disconnect(); }

  Esp8266MqttTransport(const Esp8266MqttTransport&) = delete;
  Esp8266MqttTransport& operator=(const Esp8266MqttTransport&) = delete;
  Esp8266MqttTransport(Esp8266MqttTransport&&) = delete;
  Esp8266MqttTransport& operator=(Esp8266MqttTransport&&) = delete;

  Error connect(const MqttConnectConfig& cfg) noexcept override { return engine_.connect(cfg); }
  void disconnect() noexcept override { engine_.disconnect(); }
  bool isConnected() const noexcept override { return engine_.isConnected(); }

  Error publish(std::string_view topic,
                const std::uint8_t* payload,
                std::size_t len,
                std::uint8_t qos,
                bool retained,
                int* outPacketId = nullptr) noexcept override {
    return engine_.publish(topic, payload, len, qos, retained, outPacketId);
  }

  Error subscribe(std::string_view topic,
                  std::uint8_t qos,
                  int* outPacketId = nullptr) noexcept override {
    return engine_.subscribe(topic, qos, outPacketId);
  }

  Error unsubscribe(std::string_view topic, int* outPacketId = nullptr) noexcept override {
    return engine_.unsubscribe(topic, outPacketId);
  }

  void poll(TransportEventCallback cb, void* ctx) noexcept override { engine_.poll(cb, ctx); }

 private:
  Esp8266ByteStream stream_{};
  StreamMqttTransport engine_;
};

static_assert(sizeof(Esp8266MqttTransport) <= 4096,
              "Esp8266MqttTransport exceeds ESP8266 DRAM budget");

#endif

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_TRANSPORT_H
