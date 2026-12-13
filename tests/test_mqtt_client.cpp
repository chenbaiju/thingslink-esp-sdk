#include "ThingsLink.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace {

int gPassed = 0;
int gFailed = 0;

void checkImpl(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::fprintf(stderr, "FAIL test_mqtt_client.cpp:%d: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

using namespace thingslink::esp;

constexpr char kHost[] = "mqtt.thingslink.io";
constexpr char kAccessToken[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr char kAccessToken2[] =
    "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
constexpr char kProjectKey[] =
    "tlp1.proj_1.AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAE";
constexpr char kProjectKey2[] =
    "tlp1.proj_2.zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzI";
constexpr char kDeviceKey[] = "dev_01";
constexpr char kWifiSsid[] = "OfficeWiFi";
constexpr char kWifiPass[] = "SuperSecretWifiPass98765!";
constexpr std::uint64_t kBaseServerUtcMs = 1788165000000ULL;

struct FakePlatform {
  std::uint64_t nowMs{1000};
  std::uint32_t prngState{0x13579BDFU};
  bool failRandom{false};
  bool wifiConnected{true};
  int wifiConnectCalls{0};
  int wifiDisconnectCalls{0};
  std::string lastWifiSsid;
  std::string lastWifiPass;
  std::vector<std::string> logs;

  static std::uint64_t monotonicMs(void* ctx) noexcept {
    return static_cast<FakePlatform*>(ctx)->nowMs;
  }

  static bool fillRandom(std::uint8_t* buf, std::size_t len, void* ctx) noexcept {
    auto* self = static_cast<FakePlatform*>(ctx);
    if (self->failRandom) {
      return false;
    }
    for (std::size_t i = 0; i < len; ++i) {
      std::uint32_t x = self->prngState;
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      self->prngState = x;
      buf[i] = static_cast<std::uint8_t>(x & 0xFFU);
    }
    return true;
  }

  static bool wifiIsConnected(void* ctx) noexcept {
    return static_cast<FakePlatform*>(ctx)->wifiConnected;
  }

  static void wifiConnect(const char* ssid, const char* pass, void* ctx) noexcept {
    auto* self = static_cast<FakePlatform*>(ctx);
    ++self->wifiConnectCalls;
    self->lastWifiSsid = ssid ? ssid : "";
    self->lastWifiPass = pass ? pass : "";
  }

  static void wifiDisconnect(void* ctx) noexcept {
    auto* self = static_cast<FakePlatform*>(ctx);
    ++self->wifiDisconnectCalls;
  }

  static void log(LogLevel, const char* msg, void* ctx) noexcept {
    auto* self = static_cast<FakePlatform*>(ctx);
    if (msg != nullptr) {
      self->logs.emplace_back(msg);
    }
  }

  PlatformHooks hooks() noexcept {
    PlatformHooks h{};
    h.monotonicMs = &FakePlatform::monotonicMs;
    h.fillRandom = &FakePlatform::fillRandom;
    h.wifiIsConnected = &FakePlatform::wifiIsConnected;
    h.wifiConnect = &FakePlatform::wifiConnect;
    h.wifiDisconnect = &FakePlatform::wifiDisconnect;
    h.log = &FakePlatform::log;
    h.ctx = this;
    return h;
  }
};

struct PublishedFrame {
  std::string topic;
  std::string payload;
  std::uint8_t qos{0};
  bool retained{false};
  int packetId{0};
};

struct SubscribedRecord {
  std::string topic;
  std::uint8_t qos{0};
  int packetId{0};
};

struct QueuedMockEvent {
  TransportEventType type{TransportEventType::Disconnected};
  int packetId{0};
  std::uint8_t grantedQos{1};
  int nativeCode{0};
  std::string topic;
  std::string payload;
};

class MockMqttTransport final : public IMqttTransport {
 public:
  Error nextConnectResult{Error::Ok};
  int connectCalls{0};
  int disconnectCalls{0};
  int nextPacketId{1};
  bool connected{false};

  std::string lastHost;
  std::uint16_t lastPort{0};
  std::string lastClientId;
  std::string lastUsername;
  std::string lastPassword;
  bool lastUseTls{false};
  bool lastAllowInsecure{false};
  const char* lastCaCert{nullptr};
  TransportMode lastTransportMode{TransportMode::MqttTls};
  std::string lastWebsocketPath;

  std::vector<PublishedFrame> published;
  std::vector<SubscribedRecord> subscribed;
  std::vector<std::string> unsubscribed;
  std::deque<QueuedMockEvent> events;

  Error connect(const MqttConnectConfig& cfg) noexcept override {
    ++connectCalls;
    lastHost = cfg.host ? cfg.host : "";
    lastPort = cfg.port;
    lastClientId = cfg.clientId ? cfg.clientId : "";
    lastUsername = cfg.username ? cfg.username : "";
    lastPassword = cfg.password ? cfg.password : "";
    lastUseTls = cfg.useTls;
    lastAllowInsecure = cfg.allowInsecureSkipVerify;
    lastCaCert = cfg.caCertPem;
    lastTransportMode = cfg.transportMode;
    lastWebsocketPath = cfg.websocketPath ? cfg.websocketPath : "";
    if (nextConnectResult != Error::Ok) {
      return nextConnectResult;
    }
    return Error::Ok;
  }

  void disconnect() noexcept override {
    ++disconnectCalls;
    connected = false;
  }

  bool isConnected() const noexcept override { return connected; }

  Error publish(std::string_view topic,
                const std::uint8_t* payload,
                std::size_t len,
                std::uint8_t qos,
                bool retained,
                int* outPacketId) noexcept override {
    if (!connected) {
      return Error::NotConnected;
    }
    const int pkt = nextPacketId++;
    PublishedFrame f{};
    f.topic.assign(topic.data(), topic.size());
    if (payload != nullptr && len > 0) {
      f.payload.assign(reinterpret_cast<const char*>(payload), len);
    }
    f.qos = qos;
    f.retained = retained;
    f.packetId = pkt;
    published.push_back(f);
    if (outPacketId != nullptr) {
      *outPacketId = pkt;
    }
    return Error::Ok;
  }

  Error subscribe(std::string_view topic,
                  std::uint8_t qos,
                  int* outPacketId) noexcept override {
    if (!connected) {
      return Error::NotConnected;
    }
    const int pkt = nextPacketId++;
    SubscribedRecord r{};
    r.topic.assign(topic.data(), topic.size());
    r.qos = qos;
    r.packetId = pkt;
    subscribed.push_back(r);
    if (outPacketId != nullptr) {
      *outPacketId = pkt;
    }
    return Error::Ok;
  }

  Error unsubscribe(std::string_view topic, int* outPacketId) noexcept override {
    if (!connected) {
      return Error::NotConnected;
    }
    const int pkt = nextPacketId++;
    unsubscribed.emplace_back(topic.data(), topic.size());
    if (outPacketId != nullptr) {
      *outPacketId = pkt;
    }
    return Error::Ok;
  }

  void poll(TransportEventCallback cb, void* ctx) noexcept override {
    while (!events.empty()) {
      QueuedMockEvent q = events.front();
      events.pop_front();
      if (q.type == TransportEventType::Connected) {
        connected = true;
      } else if (q.type == TransportEventType::Disconnected ||
                 q.type == TransportEventType::AuthRejected ||
                 q.type == TransportEventType::TlsFailed) {
        connected = false;
      }
      if (cb != nullptr) {
        TransportEvent ev{};
        ev.type = q.type;
        ev.packetId = q.packetId;
        ev.grantedQos = q.grantedQos;
        ev.nativeCode = q.nativeCode;
        ev.topic = q.topic;
        ev.payload = reinterpret_cast<const std::uint8_t*>(q.payload.data());
        ev.payloadLen = q.payload.size();
        cb(ev, ctx);
      }
    }
  }

  void pushEvent(TransportEventType type, int packetId = 0, std::uint8_t grantedQos = 1) {
    QueuedMockEvent q{};
    q.type = type;
    q.packetId = packetId;
    q.grantedQos = grantedQos;
    events.push_back(q);
  }

  void pushMessage(std::string_view topic, std::string_view payload) {
    QueuedMockEvent q{};
    q.type = TransportEventType::Message;
    q.topic.assign(topic.data(), topic.size());
    q.payload.assign(payload.data(), payload.size());
    events.push_back(q);
  }
};

std::string extractJsonStringField(const std::string& json, const std::string& field) {
  const std::string needle = "\"" + field + "\":\"";
  const std::size_t start = json.find(needle);
  if (start == std::string::npos) {
    return "";
  }
  const std::size_t valStart = start + needle.size();
  const std::size_t valEnd = json.find('"', valStart);
  if (valEnd == std::string::npos) {
    return "";
  }
  return json.substr(valStart, valEnd - valStart);
}

void driveToReady(ThingsLinkMQTT& client,
                  MockMqttTransport& transport,
                  FakePlatform& plat,
                  std::uint64_t serverUtcMs = kBaseServerUtcMs) {
  // 1. Trigger connect
  client.loop();
  CHECK(client.state() == ConnectionState::MqttConnecting);

  // 2. Deliver Connected -> triggers 4 core subscriptions
  const std::size_t subsBefore = transport.subscribed.size();
  transport.pushEvent(TransportEventType::Connected);
  plat.nowMs += 10;
  client.loop();
  CHECK(client.state() == ConnectionState::Subscribing);
  CHECK(transport.subscribed.size() >= subsBefore + 4);

  // 3. Deliver SUBACK (QoS 1) for all 4 core topics
  for (std::size_t i = 0; i < 4; ++i) {
    transport.pushEvent(TransportEventType::Subscribed,
                        transport.subscribed[subsBefore + i].packetId, 1U);
  }
  plat.nowMs += 10;
  client.loop();

  if (client.state() == ConnectionState::TimeSyncing) {
    // 4. Find latest up/time/request and reply with down/time/reply
    CHECK(!transport.published.empty());
    const PublishedFrame& req = transport.published.back();
    CHECK(req.topic == "tc/v1/proj_1/dev_01/up/time/request");
    const std::string nonce = extractJsonStringField(req.payload, "requestId");
    CHECK(isValidHex32(nonce));
    const std::string replyBody =
        "{\"requestId\":\"" + nonce + "\",\"serverTimeMs\":" +
        std::to_string(serverUtcMs) + ",\"resolutionMs\":1}";
    transport.pushMessage("tc/v1/proj_1/dev_01/down/time/reply", replyBody);
    plat.nowMs += 40;
    client.loop();
  }
  CHECK(client.state() == ConnectionState::Ready);
  CHECK(client.isReady());
}

void testTransportHelpers() {
  MqttConnectConfig cfg{};
  cfg.host = kHost;
  cfg.port = 8883;
  cfg.clientId = "tl-esp-proj_1-dev_01";
  cfg.username = kAccessToken;
  cfg.password = kProjectKey;
  CHECK(validateMqttConnectConfig(cfg) == Error::Ok);

  MqttConnectConfig badHost = cfg;
  badHost.host = "mqtt://bad.host";
  CHECK(validateMqttConnectConfig(badHost) == Error::InvalidArgument);
  MqttConnectConfig badPort = cfg;
  badPort.port = 0;
  CHECK(validateMqttConnectConfig(badPort) == Error::InvalidArgument);
  MqttConnectConfig badCid = cfg;
  badCid.clientId = "";
  CHECK(validateMqttConnectConfig(badCid) == Error::InvalidIdentity);
  MqttConnectConfig badPass = cfg;
  badPass.password = "";
  CHECK(validateMqttConnectConfig(badPass) == Error::InvalidCredentials);

  // MqttFragmentAssembler: single & multi-fragment reassembly and rejection cases
  MqttFragmentAssembler asmObj;
  const std::string part1 = "{\"hello\":";
  const std::string part2 = "\"world\",";
  const std::string part3 = "\"ok\":true}";
  const std::size_t total = part1.size() + part2.size() + part3.size();

  CHECK(asmObj.pushFragment(7, "tc/v1/p/d/down/property/get/reply",
                            reinterpret_cast<const std::uint8_t*>(part1.data()),
                            part1.size(), 0, total) == MqttFragmentAssembler::Result::Incomplete);
  CHECK(asmObj.isActive());
  CHECK(asmObj.pushFragment(7, "",
                            reinterpret_cast<const std::uint8_t*>(part2.data()),
                            part2.size(), part1.size(), total) ==
        MqttFragmentAssembler::Result::Incomplete);
  CHECK(asmObj.pushFragment(7, "",
                            reinterpret_cast<const std::uint8_t*>(part3.data()),
                            part3.size(), part1.size() + part2.size(), total) ==
        MqttFragmentAssembler::Result::Complete);
  CHECK(!asmObj.isActive());
  CHECK(asmObj.topic() == "tc/v1/p/d/down/property/get/reply");
  CHECK(std::string_view(reinterpret_cast<const char*>(asmObj.payload()), asmObj.payloadLen()) ==
        part1 + part2 + part3);

  // Empty 0-byte payload on DATA stream allowed as single frame
  CHECK(asmObj.pushFragment(8, "tc/v1/p/d/down/data/raw", nullptr, 0, 0, 0) ==
        MqttFragmentAssembler::Result::Complete);
  CHECK(asmObj.payloadLen() == 0);

  // Reject non-contiguous offset, wrong packetId, oversized total, overlapping fragment 0
  CHECK(asmObj.pushFragment(9, "tc/v1/p/d/down/t",
                            reinterpret_cast<const std::uint8_t*>(part1.data()),
                            part1.size(), 0, total) == MqttFragmentAssembler::Result::Incomplete);
  CHECK(asmObj.pushFragment(9, "",
                            reinterpret_cast<const std::uint8_t*>(part2.data()),
                            part2.size(), part1.size() + 1, total) ==
        MqttFragmentAssembler::Result::Rejected);
  CHECK(!asmObj.isActive());

  CHECK(asmObj.pushFragment(10, "tc/v1/p/d/down/t",
                            reinterpret_cast<const std::uint8_t*>(part1.data()),
                            part1.size(), 0, total) == MqttFragmentAssembler::Result::Incomplete);
  CHECK(asmObj.pushFragment(11, "",
                            reinterpret_cast<const std::uint8_t*>(part2.data()),
                            part2.size(), part1.size(), total) ==
        MqttFragmentAssembler::Result::Rejected);

  CHECK(asmObj.pushFragment(12, "tc/v1/p/d/down/t",
                            reinterpret_cast<const std::uint8_t*>(part1.data()),
                            part1.size(), 0, kMaxJsonBytes + 1) ==
        MqttFragmentAssembler::Result::Rejected);

  CHECK(asmObj.pushFragment(13, "tc/v1/p/d/down/t",
                            reinterpret_cast<const std::uint8_t*>(part1.data()),
                            part1.size(), 0, total) == MqttFragmentAssembler::Result::Incomplete);
  CHECK(asmObj.pushFragment(13, "tc/v1/p/d/down/t",
                            reinterpret_cast<const std::uint8_t*>(part1.data()),
                            part1.size(), 0, total) ==
        MqttFragmentAssembler::Result::Rejected);

  // classifyEspMqttError positive & negative cases
  {
    EspMqttErrorInfo info{};
    info.errorKind = EspMqttErrorKind::ConnectionRefused;
    info.connectReturnCode = kMqttConnRefuseBadUsername;
    auto c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::AuthRejected);
    CHECK(c.nativeCode == kMqttConnRefuseBadUsername);

    info.connectReturnCode = kMqttConnRefuseNotAuthorized;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::AuthRejected);

    // SERVER_UNAVAILABLE (3) must be transient Disconnected, not permanent AuthRejected.
    info.connectReturnCode = 3;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::Disconnected);
    CHECK(c.nativeCode == 3);
  }
  {
    // X.509 cert verify flags != 0 -> TlsFailed
    EspMqttErrorInfo info{};
    info.errorKind = EspMqttErrorKind::TcpTransport;
    info.useTls = true;
    info.espTlsCertVerifyFlags = 0x08;
    auto c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::TlsFailed);
    CHECK(c.nativeCode == 0x08);

    // mbedTLS MBEDTLS_ERR_X509_CERT_VERIFY_FAILED (-0x2700 and +0x2700) -> TlsFailed
    info = EspMqttErrorInfo{};
    info.errorKind = EspMqttErrorKind::TcpTransport;
    info.useTls = true;
    info.espTlsStackErr = -0x2700;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::TlsFailed);
    CHECK(c.nativeCode == -0x2700);

    info.espTlsStackErr = 0x2700;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::TlsFailed);
    CHECK(c.nativeCode == 0x2700);

    // mbedTLS MBEDTLS_ERR_X509_INVALID_FORMAT (-0x2180 / +0x2180) & ESP_ERR_MBEDTLS_X509_CRT_PARSE_FAILED -> TlsFailed
    info.espTlsStackErr = -0x2180;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::TlsFailed);
    CHECK(c.nativeCode == -0x2180);

    info.espTlsStackErr = 0x2180;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::TlsFailed);
    CHECK(c.nativeCode == 0x2180);

    info = EspMqttErrorInfo{};
    info.errorKind = EspMqttErrorKind::TcpTransport;
    info.useTls = true;
    info.espTlsLastEspErr = kEspErrMbedtlsX509CrtParseFailed;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::TlsFailed);
    CHECK(c.nativeCode == kEspErrMbedtlsX509CrtParseFailed);

    info.espTlsLastEspErr = kEspErrMbedtlsCertPartlyOk;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::TlsFailed);
    CHECK(c.nativeCode == kEspErrMbedtlsCertPartlyOk);

    // Explicit empty CA PEM ("") under strict TLS must fail-closed before dialing TCP.
    {
      MqttConnectConfig badCaCfg{};
      badCaCfg.host = "mqtt.example.thingslink.io";
      badCaCfg.port = 8883;
      badCaCfg.clientId = "d:proj:dev";
      badCaCfg.username = kAccessToken;
      badCaCfg.password = kProjectKey;
      badCaCfg.useTls = true;
      badCaCfg.allowInsecureSkipVerify = false;
      badCaCfg.caCertPem = "";
      CHECK(validateMqttConnectConfig(badCaCfg) == Error::TlsFailed);

      // nullptr CA PEM remains valid (system CA bundle mode on ESP32).
      badCaCfg.caCertPem = nullptr;
      CHECK(validateMqttConnectConfig(badCaCfg) == Error::Ok);

      // Dev skip-verify allows empty CA PEM.
      badCaCfg.caCertPem = "";
      badCaCfg.allowInsecureSkipVerify = true;
      CHECK(validateMqttConnectConfig(badCaCfg) == Error::Ok);
    }

    // Transient DNS failure -> Disconnected (must allow backoff reconnect)
    info = EspMqttErrorInfo{};
    info.errorKind = EspMqttErrorKind::TcpTransport;
    info.useTls = true;
    info.espTlsLastEspErr = 0x8002;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::Disconnected);

    // Transient TLS handshake timeout -> Disconnected
    info = EspMqttErrorInfo{};
    info.errorKind = EspMqttErrorKind::TcpTransport;
    info.useTls = true;
    info.espTlsLastEspErr = 0x8005;
    info.espTlsStackErr = -0x6800;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::Disconnected);

    // Transient MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY (-0x7880) -> Disconnected
    info = EspMqttErrorInfo{};
    info.errorKind = EspMqttErrorKind::TcpTransport;
    info.useTls = true;
    info.espTlsStackErr = -0x7880;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::Disconnected);

    // Transient socket reset -> Disconnected
    info = EspMqttErrorInfo{};
    info.errorKind = EspMqttErrorKind::TcpTransport;
    info.useTls = true;
    info.espTransportSockErrno = 104;
    c = classifyEspMqttError(info);
    CHECK(c.eventType == TransportEventType::Disconnected);
    CHECK(c.nativeCode == 104);
  }
}

void testCredentialsAndTlsDefaults() {
  // Primary 4-param v2 constructor auto-extracts projectCode and builds clientId.
  ThingsLinkMQTT v2Direct(kHost, kAccessToken, kProjectKey, kDeviceKey);
  CHECK(v2Direct.state() == ConnectionState::Idle);
  CHECK(v2Direct.getProjectCode() == "proj_1");
  CHECK(v2Direct.getDeviceKey() == kDeviceKey);
  CHECK(v2Direct.getClientId() == "tl-esp-proj_1-dev_01");
  CHECK(v2Direct.getLastError() == Error::Ok);

  // Invalid credentials in v2 constructor leave Uninitialized.
  ThingsLinkMQTT v2Bad(kHost, "short-token", kProjectKey, kDeviceKey);
  CHECK(v2Bad.state() == ConnectionState::Uninitialized);
  CHECK(v2Bad.getLastError() == Error::InvalidCredentials);

  MockMqttTransport transport;
  FakePlatform plat;
  ThingsLinkMQTT client(&transport, plat.hooks());
  CHECK(client.state() == ConnectionState::Uninitialized);

  // Reject bad host / port / deviceKey / projectKey
  CHECK(client.configureV2Credentials("bad/host", kAccessToken, kProjectKey, kDeviceKey) ==
        Error::InvalidArgument);
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey, 0) ==
        Error::InvalidArgument);
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, "_bad_dev") ==
        Error::InvalidIdentity);
  CHECK(client.configureV2Credentials(kHost, kAccessToken, "tlp1.proj.bad", kDeviceKey) ==
        Error::InvalidCredentials);

  // Valid v2 credentials + default TLS flags
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
  client.loop();
  CHECK(transport.connectCalls == 1);
  CHECK(transport.lastHost == kHost);
  CHECK(transport.lastPort == 8883U);
  CHECK(transport.lastClientId == "tl-esp-proj_1-dev_01");
  CHECK(transport.lastUsername == kAccessToken);
  CHECK(transport.lastPassword == kProjectKey);
  CHECK(transport.lastUseTls);
  CHECK(!transport.lastAllowInsecure);
  CHECK(transport.lastCaCert == nullptr);

  // Explicit CA cert & dev flags
  static constexpr char kFakePem[] = "-----BEGIN CERTIFICATE-----\nFAKE\n-----END CERTIFICATE-----\n";
  client.setCACert(kFakePem);
  client.allowInsecureDevelopment(true, false);
  CHECK(client.reconnect() == Error::Ok);
  client.loop();
  CHECK(transport.lastUseTls);
  CHECK(transport.lastAllowInsecure);
  CHECK(transport.lastCaCert == kFakePem);

  // Legacy credentials format: username = "{projectCode}/{deviceKey}", password = accessToken
  CHECK(client.configureLegacyCredentials(kHost, "proj_legacy", "dev_99", kAccessToken, 1883) ==
        Error::Ok);
  client.allowInsecureDevelopment(false, true);
  client.loop();
  CHECK(transport.lastUsername == "proj_legacy/dev_99");
  CHECK(transport.lastPassword == kAccessToken);
  CHECK(transport.lastPort == 1883U);
  CHECK(!transport.lastUseTls);

  // clearCredentials resets state & identity
  client.clearCredentials();
  CHECK(client.state() == ConnectionState::Uninitialized);
  CHECK(client.getProjectCode().empty());
  CHECK(client.getDeviceKey().empty());
  CHECK(client.getClientId().empty());
}

void testWifiManagedAndExternal() {
  MockMqttTransport transport;
  FakePlatform plat;
  plat.wifiConnected = false;

  ThingsLinkMQTT client(&transport, plat.hooks());
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
  CHECK(client.setWifiCredentials(kWifiSsid, kWifiPass) == Error::Ok);

  // First loop triggers wifiConnect and keeps MQTT paused in WifiConnecting.
  client.loop();
  CHECK(plat.wifiConnectCalls == 1);
  CHECK(plat.lastWifiSsid == kWifiSsid);
  CHECK(transport.connectCalls == 0);
  CHECK(client.state() == ConnectionState::WifiConnecting);

  // Timeout (15000ms) triggers wifiDisconnect.
  plat.nowMs += 15000;
  client.loop();
  CHECK(plat.wifiDisconnectCalls == 1);
  CHECK(transport.connectCalls == 0);

  // After backoff (~5..6s), retries wifiConnect.
  plat.nowMs += 6001;
  client.loop();
  CHECK(plat.wifiConnectCalls == 2);

  // Wi-Fi comes up -> MQTT connects immediately.
  plat.wifiConnected = true;
  plat.nowMs += 100;
  client.loop();
  CHECK(transport.connectCalls == 1);
  CHECK(client.state() == ConnectionState::MqttConnecting);

  // External Wi-Fi management mode must NEVER invoke wifiConnect or wifiDisconnect.
  plat.wifiConnectCalls = 0;
  plat.wifiDisconnectCalls = 0;
  client.setExternalWiFiManagement(true);
  plat.wifiConnected = false;
  plat.nowMs += 100;
  client.loop();
  CHECK(client.state() == ConnectionState::WifiConnecting);
  CHECK(plat.wifiConnectCalls == 0);
  CHECK(plat.wifiDisconnectCalls == 0);
  plat.nowMs += 20000;
  client.loop();
  CHECK(plat.wifiConnectCalls == 0);
  CHECK(plat.wifiDisconnectCalls == 0);
}

void testSubackEnforcementAndReadyFlow() {
  MockMqttTransport transport;
  FakePlatform plat;
  ThingsLinkMQTT client(&transport, plat.hooks());
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

  int connectEvents = 0;
  int readyEvents = 0;
  int timeSyncEvents = 0;
  int errorEvents = 0;
  client.onConnect([](void* c) { ++(*static_cast<int*>(c)); }, &connectEvents);
  client.onReady([](void* c) { ++(*static_cast<int*>(c)); }, &readyEvents);
  client.onTimeSynced([](void* c) { ++(*static_cast<int*>(c)); }, &timeSyncEvents);
  client.onError([](Error, const char*, void* c) { ++(*static_cast<int*>(c)); }, &errorEvents);

  // First connect: verify exact 4 core subscriptions (no down/#), then reject one with 0x80.
  client.loop();
  transport.pushEvent(TransportEventType::Connected);
  plat.nowMs += 10;
  client.loop();
  CHECK(connectEvents == 1);
  CHECK(transport.subscribed.size() == 4);
  for (const auto& s : transport.subscribed) {
    CHECK(s.qos == 1U);
    CHECK(s.topic.find("down/#") == std::string::npos);
  }
  CHECK(transport.subscribed[0].topic == "tc/v1/proj_1/dev_01/down/property/set");
  CHECK(transport.subscribed[1].topic == "tc/v1/proj_1/dev_01/down/property/get/reply");
  CHECK(transport.subscribed[2].topic == "tc/v1/proj_1/dev_01/down/command/+");
  CHECK(transport.subscribed[3].topic == "tc/v1/proj_1/dev_01/down/time/reply");

  // SUBACK 0x80 -> disconnect & backoff, never Ready.
  transport.pushEvent(TransportEventType::Subscribed, transport.subscribed[0].packetId, 0x80U);
  plat.nowMs += 10;
  client.loop();
  CHECK(client.state() == ConnectionState::Reconnecting);
  CHECK(readyEvents == 0);
  CHECK(errorEvents == 1);

  // Wait backoff, reconnect, then downgrade SUBACK to QoS 0 -> also rejected.
  plat.nowMs += 1300;
  client.loop();
  CHECK(client.state() == ConnectionState::MqttConnecting);
  const std::size_t subBase2 = transport.subscribed.size();
  transport.pushEvent(TransportEventType::Connected);
  plat.nowMs += 10;
  client.loop();
  transport.pushEvent(TransportEventType::Subscribed, transport.subscribed[subBase2].packetId, 0U);
  plat.nowMs += 10;
  client.loop();
  CHECK(client.state() == ConnectionState::Reconnecting);
  CHECK(readyEvents == 0);

  // Wait backoff (attempt 2: 2000..2400ms), complete full SUBACK + TimeSync -> Ready!
  plat.nowMs += 2500;
  driveToReady(client, transport, plat);
  CHECK(readyEvents == 1);
  CHECK(timeSyncEvents == 1);
  CHECK(client.getConnectionEstablishedCount() == 3U);
}

void testClockGatingRuntimeLogAndTimeRenewal() {
  MockMqttTransport transport;
  FakePlatform plat;
  ThingsLinkMQTT client(&transport, plat.hooks());
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

  // Connect and SUBACK all 4 core topics, but DO NOT deliver down/time/reply yet.
  client.loop();
  transport.pushEvent(TransportEventType::Connected);
  plat.nowMs += 10;
  client.loop();
  for (std::size_t i = 0; i < 4; ++i) {
    transport.pushEvent(TransportEventType::Subscribed, transport.subscribed[i].packetId, 1U);
  }
  plat.nowMs += 10;
  client.loop();
  CHECK(client.state() == ConnectionState::TimeSyncing);
  CHECK(!client.isReady());
  CHECK(!client.isTimeSynced());

  // Property & Event reports MUST be rejected before UTC sync.
  CHECK(client.reportProperty("{\"temp\":22.5}") == Error::ClockUntrusted);
  CHECK(client.reportEvent("overheat", "{\"temp\":80}", "1.0.0") == Error::ClockUntrusted);

  // Runtime log MUST succeed while MQTT is connected even without UTC sync!
  CHECK(client.reportRuntimeLog(LogLevel::Info, "boot", "started without utc") == Error::Ok);
  CHECK(client.reportRuntimeLog(LogLevel::Warn, "boot", "second log entry") == Error::Ok);
  CHECK(transport.published.size() == 3);  // 1 time/request + 2 up/log
  const PublishedFrame& log0 = transport.published[1];
  const PublishedFrame& log1 = transport.published[2];
  CHECK(log0.topic == "tc/v1/proj_1/dev_01/up/log");
  CHECK(log0.qos == 1U && !log0.retained);
  const std::string bootId0 = extractJsonStringField(log0.payload, "bootId");
  const std::string bootId1 = extractJsonStringField(log1.payload, "bootId");
  CHECK(isValidUuidV4(bootId0));
  CHECK(bootId0 == bootId1);
  CHECK(log0.payload.find("\"sequence\":\"0\"") != std::string::npos);
  CHECK(log1.payload.find("\"sequence\":\"1\"") != std::string::npos);

  // Complete time sync -> Ready.
  const std::string nonce = extractJsonStringField(transport.published[0].payload, "requestId");
  transport.pushMessage("tc/v1/proj_1/dev_01/down/time/reply",
                        "{\"requestId\":\"" + nonce + "\",\"serverTimeMs\":" +
                            std::to_string(kBaseServerUtcMs) + ",\"resolutionMs\":1}");
  plat.nowMs += 30;
  client.loop();
  CHECK(client.isReady());
  std::uint64_t utcNow = 0;
  CHECK(client.getUtcMillis(utcNow));
  CHECK(utcNow == kBaseServerUtcMs + 15ULL);

  // Advance to remaining lease < 1/5 (480001ms elapsed): loop() proactively sends renewal request.
  const std::size_t pubBeforeRenew = transport.published.size();
  plat.nowMs += 480001ULL;
  client.loop();
  CHECK(client.isReady());  // Still Ready while lease hasn't expired
  CHECK(transport.published.size() == pubBeforeRenew + 1);
  CHECK(transport.published.back().topic == "tc/v1/proj_1/dev_01/up/time/request");

  // If renewal never arrives and lease expires (600001ms total), state drops back to TimeSyncing.
  plat.nowMs += 120000ULL;
  client.loop();
  CHECK(!client.isReady());
  CHECK(client.state() == ConnectionState::TimeSyncing);
  CHECK(client.reportProperty("{\"temp\":23}") == Error::ClockUntrusted);
}

void testBackoffAndFatalAuthTlsHalt() {
  MockMqttTransport transport;
  FakePlatform plat;
  ThingsLinkMQTT client(&transport, plat.hooks());
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

  // Verify exponential backoff: 1s -> 2s -> 4s -> 8s -> 16s -> 32s -> 32s (+ 0..20% jitter).
  const std::uint64_t bases[7] = {1000, 2000, 4000, 8000, 16000, 32000, 32000};
  client.loop();
  CHECK(transport.connectCalls == 1);

  for (int i = 0; i < 7; ++i) {
    transport.pushEvent(TransportEventType::Disconnected);
    client.loop();
    CHECK(client.state() == ConnectionState::Reconnecting);
    const std::uint64_t dropTime = plat.nowMs;
    const int callsBefore = transport.connectCalls;

    // At base - 1 ms: must NOT reconnect yet.
    plat.nowMs = dropTime + bases[i] - 1ULL;
    client.loop();
    CHECK(transport.connectCalls == callsBefore);

    // At base + 20%: MUST reconnect.
    plat.nowMs = dropTime + bases[i] + (bases[i] / 5ULL);
    client.loop();
    CHECK(transport.connectCalls == callsBefore + 1);
    CHECK(client.state() == ConnectionState::MqttConnecting);
  }

  // Reaching Ready resets backoff back to 1s!
  transport.pushEvent(TransportEventType::Connected);
  plat.nowMs += 10;
  client.loop();
  const std::size_t subBase = transport.subscribed.size() - 4;
  for (std::size_t i = 0; i < 4; ++i) {
    transport.pushEvent(TransportEventType::Subscribed, transport.subscribed[subBase + i].packetId, 1U);
  }
  plat.nowMs += 10;
  client.loop();
  const std::string nonce = extractJsonStringField(transport.published.back().payload, "requestId");
  transport.pushMessage("tc/v1/proj_1/dev_01/down/time/reply",
                        "{\"requestId\":\"" + nonce + "\",\"serverTimeMs\":" +
                            std::to_string(kBaseServerUtcMs) + ",\"resolutionMs\":1}");
  plat.nowMs += 20;
  client.loop();
  CHECK(client.isReady());

  // Drop again: must reconnect within 1000..1200ms (proving backoff reset from 32s -> 1s).
  const int callsAfterReady = transport.connectCalls;
  transport.pushEvent(TransportEventType::Disconnected);
  client.loop();
  plat.nowMs += 1200ULL;
  client.loop();
  CHECK(transport.connectCalls == callsAfterReady + 1);

  // AuthRejected must permanently stop auto-reconnect until updateCredentials().
  Error lastErrCb = Error::Ok;
  client.onError([](Error e, const char*, void* c) { *static_cast<Error*>(c) = e; }, &lastErrCb);
  transport.pushEvent(TransportEventType::AuthRejected);
  client.loop();
  CHECK(client.state() == ConnectionState::AuthRejected);
  CHECK(lastErrCb == Error::AuthRejected);
  const int callsAtAuthReject = transport.connectCalls;
  for (int step = 0; step < 5; ++step) {
    plat.nowMs += 60000ULL;
    client.loop();
  }
  CHECK(transport.connectCalls == callsAtAuthReject);
  CHECK(client.state() == ConnectionState::AuthRejected);

  // updateCredentials() resumes connection with new secrets.
  CHECK(client.updateCredentials(kAccessToken2, kProjectKey2) == Error::Ok);
  CHECK(client.state() == ConnectionState::Idle);
  client.loop();
  CHECK(transport.connectCalls == callsAtAuthReject + 1);
  CHECK(transport.lastUsername == kAccessToken2);
  CHECK(transport.lastPassword == kProjectKey2);

  // TlsFailed (async event) must permanently stop auto-reconnect until reconnect().
  transport.pushEvent(TransportEventType::TlsFailed);
  client.loop();
  CHECK(client.state() == ConnectionState::TlsFailed);
  CHECK(lastErrCb == Error::TlsFailed);
  const int callsAtTlsFail = transport.connectCalls;
  plat.nowMs += 120000ULL;
  client.loop();
  CHECK(transport.connectCalls == callsAtTlsFail);

  // Explicit reconnect() resumes, and sync Error::TlsFailed from connect() also halts.
  transport.nextConnectResult = Error::TlsFailed;
  CHECK(client.reconnect() == Error::Ok);
  client.loop();
  CHECK(client.state() == ConnectionState::TlsFailed);
  CHECK(transport.connectCalls == callsAtTlsFail + 1);
  plat.nowMs += 120000ULL;
  client.loop();
  CHECK(transport.connectCalls == callsAtTlsFail + 1);

  // Explicit disconnect() stays Disconnected without auto-reconnect until reconnect().
  transport.nextConnectResult = Error::Ok;
  CHECK(client.reconnect() == Error::Ok);
  client.loop();
  client.disconnect();
  CHECK(client.state() == ConnectionState::Disconnected);
  const int callsAtDisc = transport.connectCalls;
  plat.nowMs += 120000ULL;
  client.loop();
  CHECK(transport.connectCalls == callsAtDisc);
}

void testBusinessApisAndDataStreams() {
  MockMqttTransport transport;
  FakePlatform plat;
  ThingsLinkMQTT client(&transport, plat.hooks());
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

  // Pre-register a DATA subscription before connect to verify auto-subscribe on connect.
  struct DataCapture {
    int count{0};
    std::string suffix;
    std::string payload;
  } dataCap;
  CHECK(client.subscribeData(
            "modbus/ch1",
            [](const DataMessageEvent& ev, void* c) {
              auto* cap = static_cast<DataCapture*>(c);
              ++cap->count;
              cap->suffix.assign(ev.streamSuffix.data(), ev.streamSuffix.size());
              cap->payload.assign(reinterpret_cast<const char*>(ev.payload), ev.length);
            },
            &dataCap) == Error::Ok);

  driveToReady(client, transport, plat);

  // Verify NO unsolicited property report was auto-sent upon connect/ready.
  for (const auto& f : transport.published) {
    CHECK(f.topic != "tc/v1/proj_1/dev_01/up/property/report");
  }

  // Verify pre-registered DATA stream was subscribed automatically on connect.
  bool foundDataSub = false;
  for (const auto& s : transport.subscribed) {
    if (s.topic == "tc/v1/proj_1/dev_01/down/data/modbus/ch1" && s.qos == 1U) {
      foundDataSub = true;
    }
  }
  CHECK(foundDataSub);

  // reportProperty & reportEvent
  CHECK(client.reportProperty("{\"temperature\":24.5}", "1.0.0") == Error::Ok);
  CHECK(transport.published.back().topic == "tc/v1/proj_1/dev_01/up/property/report");
  CHECK(transport.published.back().qos == 1U && !transport.published.back().retained);
  CHECK(transport.published.back().payload.find("\"modelVersion\":\"1.0.0\"") != std::string::npos);

  CHECK(client.reportEvent("overheat", "{\"temp\":88.5}", "1.0.0") == Error::Ok);
  CHECK(transport.published.back().topic == "tc/v1/proj_1/dev_01/up/event/overheat");
  CHECK(transport.published.back().qos == 1U && !transport.published.back().retained);

  // getProperties + down/property/get/reply
  struct GetReplyCapture {
    int count{0};
    std::string reqId;
    std::string body;
  } getCap;
  client.onPropertyGetReply(
      [](const PropertyGetReplyEvent& ev, void* c) {
        auto* cap = static_cast<GetReplyCapture*>(c);
        ++cap->count;
        cap->reqId.assign(ev.requestId.data(), ev.requestId.size());
        cap->body.assign(ev.bodyJson.data(), ev.bodyJson.size());
      },
      &getCap);

  char reqId[33]{};
  const std::string_view keys[2] = {"temperature", "humidity"};
  CHECK(client.getProperties(keys, 2, &reqId) == Error::Ok);
  CHECK(isValidHex32(reqId));
  CHECK(transport.published.back().topic == "tc/v1/proj_1/dev_01/up/property/get");

  const std::string replyJson =
      std::string("{\"requestId\":\"") + reqId + "\",\"properties\":{\"temperature\":24.5}}";
  transport.pushMessage("tc/v1/proj_1/dev_01/down/property/get/reply", replyJson);
  client.loop();
  CHECK(getCap.count == 1);
  CHECK(getCap.reqId == reqId);
  CHECK(getCap.body == replyJson);

  // publishData: QoS 0 and QoS 1 allowed, QoS 2 rejected, bad suffix rejected
  const std::uint8_t bin[4] = {0x01, 0x03, 0x00, 0x0A};
  CHECK(client.publishData("modbus/ch1", bin, sizeof(bin), 0U) == Error::Ok);
  CHECK(transport.published.back().topic == "tc/v1/proj_1/dev_01/up/data/modbus/ch1");
  CHECK(transport.published.back().qos == 0U);
  CHECK(client.publishData("modbus/ch1", "ping", 1U) == Error::Ok);
  CHECK(transport.published.back().qos == 1U);
  CHECK(client.publishData("modbus/ch1", "ping", 2U) == Error::InvalidArgument);
  CHECK(client.publishData("bad/+/suffix", "ping", 1U) == Error::InvalidTopic);

  // DATA downlink dispatch (raw binary payload with NUL bytes)
  const std::string rawBin("\x00\x01\x02\xFF", 4);
  transport.pushMessage("tc/v1/proj_1/dev_01/down/data/modbus/ch1", rawBin);
  client.loop();
  CHECK(dataCap.count == 1);
  CHECK(dataCap.suffix == "modbus/ch1");
  CHECK(dataCap.payload == rawBin);

  // Reconnect auto-resubscribes DATA stream
  const std::size_t subsBeforeDrop = transport.subscribed.size();
  transport.pushEvent(TransportEventType::Disconnected);
  client.loop();
  plat.nowMs += 1300;
  driveToReady(client, transport, plat);
  bool foundResub = false;
  for (std::size_t i = subsBeforeDrop; i < transport.subscribed.size(); ++i) {
    if (transport.subscribed[i].topic == "tc/v1/proj_1/dev_01/down/data/modbus/ch1") {
      foundResub = true;
    }
  }
  CHECK(foundResub);

  // unsubscribeData
  CHECK(client.unsubscribeData("modbus/ch1") == Error::Ok);
  CHECK(!transport.unsubscribed.empty());
  CHECK(transport.unsubscribed.back() == "tc/v1/proj_1/dev_01/down/data/modbus/ch1");

  // Explicit reportDeviceInfo + control char rejection + quote/backslash escaping
  CHECK(client.reportDeviceInfo("1.2.3-rc1", "0.1.0") == Error::Ok);
  CHECK(transport.published.back().topic == "tc/v1/proj_1/dev_01/up/property/report");
  CHECK(transport.published.back().payload.find("\"sdkVersion\":\"0.1.0\"") != std::string::npos);
  CHECK(transport.published.back().payload.find("\"fwVersion\":\"1.2.3-rc1\"") != std::string::npos);

  CHECK(client.reportDeviceInfo("1.0\nbad", "0.1.0") == Error::InvalidArgument);
  CHECK(client.reportDeviceInfo("1.0\rbad", "0.1.0") == Error::InvalidArgument);
  CHECK(client.reportDeviceInfo("1.0\tbad", "0.1.0") == Error::InvalidArgument);
  CHECK(client.reportDeviceInfo("1.0\x01" "bad", "0.1.0") == Error::InvalidArgument);
  CHECK(client.reportDeviceInfo("1.0\x7f" "bad", "0.1.0") == Error::InvalidArgument);
  CHECK(client.reportDeviceInfo("1.0", "0.1\n0") == Error::InvalidArgument);
  CHECK(client.reportDeviceInfo("1.0", "0.1\x7f" "0") == Error::InvalidArgument);

  CHECK(client.reportDeviceInfo("1.0-\"beta\"\\rc1", "0.1\"\\a") == Error::Ok);
  CHECK(validateJson(transport.published.back().payload) == Error::Ok);
  CHECK(transport.published.back().payload.find("\"fwVersion\":\"1.0-\\\"beta\\\"\\\\rc1\"") !=
        std::string::npos);
  CHECK(transport.published.back().payload.find("\"sdkVersion\":\"0.1\\\"\\\\a\"") !=
        std::string::npos);
}

void testCommandAndPropertySetDedupRing() {
  MockMqttTransport transport;
  FakePlatform plat;
  ThingsLinkMQTT client(&transport, plat.hooks());
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
  driveToReady(client, transport, plat);

  struct CmdState {
    ThingsLinkMQTT* client{nullptr};
    int calls{0};
    bool autoReply{true};
    bool largeReply{false};
  } cmdState{&client, 0, true, false};

  client.onCommand(
      [](const CommandEvent& ev, void* c) {
        auto* st = static_cast<CmdState*>(c);
        ++st->calls;
        if (!st->autoReply) {
          return;
        }
        if (st->largeReply) {
          std::string big = "{\"blob\":\"" + std::string(600, 'Z') + "\"}";
          CHECK(st->client->replyCommand(ev.commandId, ReplyStatus::Success, big) == Error::Ok);
        } else {
          CHECK(st->client->replyCommand(ev.commandId, ReplyStatus::Success, "{\"done\":true}") ==
                Error::Ok);
        }
      },
      &cmdState);

  // 1. Command delivery + cached byte-identical replay on duplicate delivery
  const std::string cmdId1 = "01993c89-7b21-7a31-8f90-aabbccdde001";
  const std::string cmdTopic1 = "tc/v1/proj_1/dev_01/down/command/" + cmdId1;
  const std::string cmdPayload =
      "{\"targetDeviceKey\":\"dev_01\",\"commandKey\":\"toggle\",\"input\":{\"pin\":4},\"attempt\":1}";

  const std::size_t pubBefore = transport.published.size();
  transport.pushMessage(cmdTopic1, cmdPayload);
  client.loop();
  CHECK(cmdState.calls == 1);
  CHECK(transport.published.size() == pubBefore + 1);
  const PublishedFrame firstReply = transport.published.back();
  CHECK(firstReply.topic == "tc/v1/proj_1/dev_01/up/command/" + cmdId1 + "/reply");

  // Duplicate delivery later in time: callback MUST NOT re-run; exact original bytes replayed!
  plat.nowMs += 5000;
  transport.pushMessage(cmdTopic1, cmdPayload);
  client.loop();
  CHECK(cmdState.calls == 1);
  CHECK(transport.published.size() == pubBefore + 2);
  const PublishedFrame replayedReply = transport.published.back();
  CHECK(replayedReply.topic == firstReply.topic);
  CHECK(replayedReply.payload == firstReply.payload);
  CHECK(replayedReply.qos == 1U && !replayedReply.retained);

  // 2. Duplicate while InProgress (no terminal reply sent yet): callback suppressed
  cmdState.autoReply = false;
  const std::string cmdIdInProg = "01993c89-7b21-7a31-8f90-aabbccdde002";
  transport.pushMessage("tc/v1/proj_1/dev_01/down/command/" + cmdIdInProg, cmdPayload);
  client.loop();
  CHECK(cmdState.calls == 2);
  // Send non-terminal ACK only
  CHECK(client.replyCommand(cmdIdInProg, ReplyStatus::Ack, "{}") == Error::Ok);
  const std::size_t pubAfterAck = transport.published.size();
  transport.pushMessage("tc/v1/proj_1/dev_01/down/command/" + cmdIdInProg, cmdPayload);
  client.loop();
  CHECK(cmdState.calls == 2);
  CHECK(transport.published.size() == pubAfterAck);

  // 3. Oversized (> 512B) terminal reply publishes normally; duplicate suppresses callback safely
  cmdState.autoReply = true;
  cmdState.largeReply = true;
  const std::string cmdIdBig = "01993c89-7b21-7a31-8f90-aabbccdde003";
  const std::size_t pubBeforeBig = transport.published.size();
  transport.pushMessage("tc/v1/proj_1/dev_01/down/command/" + cmdIdBig, cmdPayload);
  client.loop();
  CHECK(cmdState.calls == 3);
  CHECK(transport.published.size() == pubBeforeBig + 1);
  CHECK(transport.published.back().payload.size() > kDedupReplyMaxBytes);

  transport.pushMessage("tc/v1/proj_1/dev_01/down/command/" + cmdIdBig, cmdPayload);
  client.loop();
  CHECK(cmdState.calls == 3);
  CHECK(transport.published.size() == pubBeforeBig + 1);  // Unbuffered >512B suppressed safely

  // 4. PropertySet dedup + byte-identical FAILED reply replay
  struct PropSetState {
    ThingsLinkMQTT* client{nullptr};
    int calls{0};
  } propState{&client, 0};

  client.onPropertySet(
      [](const PropertySetEvent& ev, void* c) {
        auto* st = static_cast<PropSetState*>(c);
        ++st->calls;
        CHECK(st->client->replyPropertySet(ev.requestId, ReplyStatus::Failed, "{}",
                                           "OUT_OF_RANGE", "value too high") == Error::Ok);
      },
      &propState);

  const std::string propReqId = "01993c89-9120-7c10-82bb-aabbccdde004";
  const std::string propBody =
      "{\"targetDeviceKey\":\"dev_01\",\"requestId\":\"" + propReqId +
      "\",\"properties\":{\"limit\":999},\"attempt\":1}";
  const std::size_t pubBeforeProp = transport.published.size();
  transport.pushMessage("tc/v1/proj_1/dev_01/down/property/set", propBody);
  client.loop();
  CHECK(propState.calls == 1);
  const PublishedFrame propReply1 = transport.published.back();
  CHECK(propReply1.topic == "tc/v1/proj_1/dev_01/up/property/set/reply");

  plat.nowMs += 2000;
  transport.pushMessage("tc/v1/proj_1/dev_01/down/property/set", propBody);
  client.loop();
  CHECK(propState.calls == 1);
  CHECK(transport.published.size() == pubBeforeProp + 2);
  CHECK(transport.published.back().payload == propReply1.payload);

  // 5. Ring wraparound past kDedupSlots (16): fill 20 distinct commands without OOB, evicting oldest
  cmdState.autoReply = true;
  cmdState.largeReply = false;
  const int callsBeforeFlood = cmdState.calls;
  for (std::size_t i = 0; i < kDedupSlots + 4; ++i) {
    char idBuf[40]{};
    std::snprintf(idBuf, sizeof(idBuf), "01993c89-7b21-7a31-8f90-aabbccd0%04u",
                  static_cast<unsigned>(i));
    transport.pushMessage(std::string("tc/v1/proj_1/dev_01/down/command/") + idBuf, cmdPayload);
    client.loop();
  }
  CHECK(cmdState.calls == callsBeforeFlood + static_cast<int>(kDedupSlots + 4));
  // Oldest cmdId1 was evicted after >16 newer entries; re-sending cmdId1 invokes callback again.
  transport.pushMessage(cmdTopic1, cmdPayload);
  client.loop();
  CHECK(cmdState.calls == callsBeforeFlood + static_cast<int>(kDedupSlots + 4) + 1);
}

void testDelayedTasks() {
  MockMqttTransport transport;
  FakePlatform plat;
  ThingsLinkMQTT client(&transport, plat.hooks());

  struct TaskCounter {
    ThingsLinkMQTT* client{nullptr};
    int hits{0};
    int reentrantHits{0};
  } counter{&client, 0, 0};

  // Fill all 8 slots, 9th must return QueueFull.
  for (std::size_t i = 0; i < kMaxDelayedTasks; ++i) {
    CHECK(client.executeDelayed(
              100ULL * (i + 1ULL),
              [](void* c) { ++static_cast<TaskCounter*>(c)->hits; },
              &counter) == Error::Ok);
  }
  CHECK(client.executeDelayed(
            50, [](void* c) { ++static_cast<TaskCounter*>(c)->hits; }, &counter) == Error::QueueFull);
  CHECK(client.executeDelayed(50, nullptr, nullptr) == Error::InvalidArgument);

  plat.nowMs += 99;
  client.loop();
  CHECK(counter.hits == 0);

  plat.nowMs += 1;  // +100ms
  client.loop();
  CHECK(counter.hits == 1);

  // Now 1 slot is free; schedule a reentrant callback that schedules another delayed task.
  CHECK(client.executeDelayed(
            50,
            [](void* c) {
              auto* tc = static_cast<TaskCounter*>(c);
              ++tc->reentrantHits;
              CHECK(tc->client->executeDelayed(
                        25,
                        [](void* c2) { ++static_cast<TaskCounter*>(c2)->reentrantHits; },
                        tc) == Error::Ok);
            },
            &counter) == Error::Ok);

  plat.nowMs += 50;
  client.loop();
  CHECK(counter.reentrantHits == 1);
  plat.nowMs += 25;
  client.loop();
  CHECK(counter.reentrantHits == 2);

  // Advance past all remaining tasks.
  plat.nowMs += 1000;
  client.loop();
  CHECK(counter.hits == static_cast<int>(kMaxDelayedTasks));
}

void testZeroSecretLoggingAudit() {
  MockMqttTransport transport;
  FakePlatform plat;
  plat.wifiConnected = false;

  ThingsLinkMQTT client(&transport, plat.hooks());
  client.enableDebuggingMessages(true);
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
  CHECK(client.setWifiCredentials(kWifiSsid, kWifiPass) == Error::Ok);

  // Drive Wi-Fi connect + timeout + recovery + MQTT connect + Ready + business traffic + errors
  client.loop();
  plat.nowMs += 15000;
  client.loop();
  plat.wifiConnected = true;
  plat.nowMs += 100;
  driveToReady(client, transport, plat);

  CHECK(client.reportProperty("{\"temp\":25.0}") == Error::Ok);
  CHECK(client.reportEvent("alarm", "{\"level\":1}", "1.0.0") == Error::Ok);
  CHECK(client.reportRuntimeLog(LogLevel::Info, "audit", "diag line") == Error::Ok);
  CHECK(client.publishData("raw", "hello", 1U) == Error::Ok);

  transport.pushEvent(TransportEventType::AuthRejected);
  client.loop();
  CHECK(client.updateCredentials(kAccessToken2, kProjectKey2) == Error::Ok);
  client.loop();
  transport.pushEvent(TransportEventType::TlsFailed);
  client.loop();
  client.disconnect();

  CHECK(!plat.logs.empty());
  const std::string secretSubstrings[] = {
      kAccessToken,
      kAccessToken2,
      kProjectKey,
      kProjectKey2,
      "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAE",
      "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzI",
      kWifiPass,
      std::string(kAccessToken).substr(0, 16),
      std::string(kAccessToken2).substr(0, 16),
  };

  for (const auto& line : plat.logs) {
    for (const auto& secret : secretSubstrings) {
      CHECK(line.find(secret) == std::string::npos);
    }
  }
}

void testWifiFlapPreservesBackoffAndWatchdogs() {
  // 1. Wi-Fi flap during MQTT backoff must NOT bypass remaining backoff window.
  {
    MockMqttTransport transport;
    FakePlatform plat;
    ThingsLinkMQTT client(&transport, plat.hooks());
    CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

    client.loop();
    CHECK(transport.connectCalls == 1);
    // Drive 3 consecutive disconnects so 3rd backoff window is 4000..4800ms.
    for (int i = 0; i < 3; ++i) {
      transport.pushEvent(TransportEventType::Disconnected);
      client.loop();
      CHECK(client.state() == ConnectionState::Reconnecting);
      if (i < 2) {
        plat.nowMs += (i == 0 ? 1200ULL : 2400ULL);
        client.loop();
      }
    }
    const std::uint64_t thirdDropMs = plat.nowMs;
    const int callsBeforeFlap = transport.connectCalls;

    // Wi-Fi drops and recovers 100ms later (well before 4000ms backoff expires).
    plat.wifiConnected = false;
    plat.nowMs = thirdDropMs + 50ULL;
    client.loop();
    CHECK(client.state() == ConnectionState::WifiConnecting);

    plat.wifiConnected = true;
    plat.nowMs = thirdDropMs + 100ULL;
    client.loop();
    CHECK(client.state() == ConnectionState::Reconnecting);
    CHECK(transport.connectCalls == callsBeforeFlap);

    // Still before 4000ms: must NOT connect early.
    plat.nowMs = thirdDropMs + 3999ULL;
    client.loop();
    CHECK(transport.connectCalls == callsBeforeFlap);

    // Once backoff expires (<= 4800ms): reconnects normally.
    plat.nowMs = thirdDropMs + 4800ULL;
    client.loop();
    CHECK(transport.connectCalls == callsBeforeFlap + 1);
    CHECK(client.state() == ConnectionState::MqttConnecting);
  }

  // 2. MqttConnecting timeout watchdog (kMqttConnectTimeoutMs).
  {
    MockMqttTransport transport;
    FakePlatform plat;
    ThingsLinkMQTT client(&transport, plat.hooks());
    CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

    const std::uint64_t t0 = plat.nowMs;
    client.loop();
    CHECK(client.state() == ConnectionState::MqttConnecting);
    CHECK(transport.connectCalls == 1);

    plat.nowMs = t0 + kMqttConnectTimeoutMs - 1ULL;
    client.loop();
    CHECK(client.state() == ConnectionState::MqttConnecting);

    const int discBefore = transport.disconnectCalls;
    plat.nowMs = t0 + kMqttConnectTimeoutMs;
    client.loop();
    CHECK(client.state() == ConnectionState::Reconnecting);
    CHECK(transport.disconnectCalls == discBefore + 1);

    // After backoff (1000..1200ms), retries connect.
    plat.nowMs += 1200ULL;
    client.loop();
    CHECK(transport.connectCalls == 2);
    CHECK(client.state() == ConnectionState::MqttConnecting);
  }

  // 3. Subscribing timeout watchdog (3/4 SUBACKs then timeout >= kSubackTimeoutMs).
  {
    MockMqttTransport transport;
    FakePlatform plat;
    ThingsLinkMQTT client(&transport, plat.hooks());
    CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

    int disconnectEvents = 0;
    client.onDisconnect([](void* c) { ++(*static_cast<int*>(c)); }, &disconnectEvents);

    client.loop();
    transport.pushEvent(TransportEventType::Connected);
    plat.nowMs += 10;
    const std::uint64_t subEnteredMs = plat.nowMs;
    client.loop();
    CHECK(client.state() == ConnectionState::Subscribing);
    CHECK(transport.subscribed.size() == 4);

    // Deliver only 3 of 4 SUBACKs.
    for (std::size_t i = 0; i < 3; ++i) {
      transport.pushEvent(TransportEventType::Subscribed, transport.subscribed[i].packetId, 1U);
    }
    plat.nowMs = subEnteredMs + kSubackTimeoutMs - 1ULL;
    client.loop();
    CHECK(client.state() == ConnectionState::Subscribing);
    CHECK(disconnectEvents == 0);

    // Reach kSubackTimeoutMs -> disconnects and enters backoff Reconnecting.
    plat.nowMs = subEnteredMs + kSubackTimeoutMs;
    client.loop();
    CHECK(client.state() == ConnectionState::Reconnecting);
    CHECK(disconnectEvents == 1);

    plat.nowMs += 1200ULL;
    client.loop();
    CHECK(client.state() == ConnectionState::MqttConnecting);
    CHECK(transport.connectCalls == 2);
  }
}

void testIdentityBrokerIsolationAndSetTransportReset() {
  MockMqttTransport transport1;
  MockMqttTransport transport2;
  FakePlatform plat;
  ThingsLinkMQTT client(&transport1, plat.hooks());
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
  driveToReady(client, transport1, plat);

  // Establish bootId, logSequence, and a cached command reply on (proj_1, dev_01).
  CHECK(client.reportRuntimeLog(LogLevel::Info, "sys", "entry 0") == Error::Ok);
  const std::string bootIdInitial = extractJsonStringField(transport1.published.back().payload, "bootId");
  CHECK(isValidUuidV4(bootIdInitial));
  CHECK(transport1.published.back().payload.find("\"sequence\":\"0\"") != std::string::npos);

  struct CmdCounter {
    ThingsLinkMQTT* client{nullptr};
    int count{0};
  } cmdCounter{&client, 0};
  client.onCommand(
      [](const CommandEvent& ev, void* c) {
        auto* cc = static_cast<CmdCounter*>(c);
        ++cc->count;
        CHECK(cc->client->replyCommand(ev.commandId, ReplyStatus::Success, "{\"ok\":1}") ==
              Error::Ok);
      },
      &cmdCounter);

  const std::string cmdId = "01993c89-7b21-7a31-8f90-aabbccdde901";
  const std::string cmdPayloadDev1 =
      "{\"targetDeviceKey\":\"dev_01\",\"commandKey\":\"ping\",\"input\":{},\"attempt\":1}";
  transport1.pushMessage("tc/v1/proj_1/dev_01/down/command/" + cmdId, cmdPayloadDev1);
  client.loop();
  CHECK(cmdCounter.count == 1);
  const std::string cachedReplyPayload = transport1.published.back().payload;

  // 1. Same device + same broker credential rotation: MUST preserve dedup ring, bootId, logSequence!
  CHECK(client.updateCredentials(kAccessToken2, kProjectKey) == Error::Ok);
  CHECK(client.isTimeSynced());  // Same broker & identity retains valid lease across rotation
  driveToReady(client, transport1, plat);

  CHECK(client.reportRuntimeLog(LogLevel::Info, "sys", "entry 1") == Error::Ok);
  CHECK(extractJsonStringField(transport1.published.back().payload, "bootId") == bootIdInitial);
  CHECK(transport1.published.back().payload.find("\"sequence\":\"1\"") != std::string::npos);

  // Re-deliver same cmdId after same-device rotation: dedup ring replays without re-running callback.
  const std::size_t pubBeforeReplay = transport1.published.size();
  transport1.pushMessage("tc/v1/proj_1/dev_01/down/command/" + cmdId, cmdPayloadDev1);
  client.loop();
  CHECK(cmdCounter.count == 1);
  CHECK(transport1.published.size() == pubBeforeReplay + 1);
  CHECK(transport1.published.back().payload == cachedReplyPayload);

  // 2. Same device switching broker host: MUST reset timeSync_ while preserving bootId/dedup.
  CHECK(client.configureV2Credentials("mqtt2.thingslink.io", kAccessToken2, kProjectKey, kDeviceKey) ==
        Error::Ok);
  CHECK(!client.isTimeSynced());
  driveToReady(client, transport1, plat);
  CHECK(client.reportRuntimeLog(LogLevel::Info, "sys", "entry 2") == Error::Ok);
  CHECK(extractJsonStringField(transport1.published.back().payload, "bootId") == bootIdInitial);
  CHECK(transport1.published.back().payload.find("\"sequence\":\"2\"") != std::string::npos);

  // 3. Switching deviceKey via updateCredentials: MUST clear dedup, reset bootId/seq & timeSync!
  CHECK(client.updateCredentials(kAccessToken, kProjectKey, "dev_02") == Error::Ok);
  CHECK(!client.isTimeSynced());

  // Drive dev_02 to Ready on transport1.
  client.loop();
  const std::size_t subsDev2 = transport1.subscribed.size();
  transport1.pushEvent(TransportEventType::Connected);
  plat.nowMs += 10;
  client.loop();
  for (std::size_t i = 0; i < 4; ++i) {
    transport1.pushEvent(TransportEventType::Subscribed, transport1.subscribed[subsDev2 + i].packetId, 1U);
  }
  plat.nowMs += 10;
  client.loop();
  const std::string nonceDev2 = extractJsonStringField(transport1.published.back().payload, "requestId");
  transport1.pushMessage("tc/v1/proj_1/dev_02/down/time/reply",
                         "{\"requestId\":\"" + nonceDev2 + "\",\"serverTimeMs\":" +
                             std::to_string(kBaseServerUtcMs) + ",\"resolutionMs\":1}");
  plat.nowMs += 30;
  client.loop();
  CHECK(client.isReady());

  // New bootId and logSequence reset to 0.
  CHECK(client.reportRuntimeLog(LogLevel::Info, "sys", "dev2 first") == Error::Ok);
  const std::string bootIdDev2 = extractJsonStringField(transport1.published.back().payload, "bootId");
  CHECK(isValidUuidV4(bootIdDev2));
  CHECK(bootIdDev2 != bootIdInitial);
  CHECK(transport1.published.back().payload.find("\"sequence\":\"0\"") != std::string::npos);

  // Old dedup slot was cleared: same cmdId invokes callback fresh for dev_02!
  const std::string cmdPayloadDev2 =
      "{\"targetDeviceKey\":\"dev_02\",\"commandKey\":\"ping\",\"input\":{},\"attempt\":1}";
  transport1.pushMessage("tc/v1/proj_1/dev_02/down/command/" + cmdId, cmdPayloadDev2);
  client.loop();
  CHECK(cmdCounter.count == 2);

  // 4. Switching projectCode via updateCredentials: also resets timeSync_, bootId, logSequence, dedup.
  CHECK(client.updateCredentials(kAccessToken2, kProjectKey2) == Error::Ok);
  CHECK(!client.isTimeSynced());
  CHECK(client.getProjectCode() == "proj_2");

  // 5. setTransport() while active disconnects old transport, clears pending time sync, resets to Idle.
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
  driveToReady(client, transport1, plat);
  CHECK(client.state() == ConnectionState::Ready);
  const int discOldBefore = transport1.disconnectCalls;
  client.setTransport(&transport2);
  CHECK(transport1.disconnectCalls == discOldBefore + 1);
  CHECK(!client.isMqttConnected());
  CHECK(client.state() == ConnectionState::Idle);
  client.loop();
  CHECK(transport2.connectCalls == 1);
  CHECK(client.state() == ConnectionState::MqttConnecting);
}

void testWssUriParsingAndValidation() {
  ParsedMqttWssEndpoint ep{};

  // Positives: default port (443) + default path ("/mqtt")
  CHECK(parseMqttWssUri("wss://mqtt.example.thingslink.io", ep) == Error::Ok);
  CHECK(std::string_view(ep.host) == "mqtt.example.thingslink.io");
  CHECK(ep.port == kDefaultMqttWssPort);
  CHECK(std::string_view(ep.path) == "/mqtt");

  // Explicit 443 + /mqtt
  CHECK(parseMqttWssUri("wss://mqtt.example.thingslink.io:443/mqtt", ep) == Error::Ok);
  CHECK(std::string_view(ep.host) == "mqtt.example.thingslink.io");
  CHECK(ep.port == 443U);
  CHECK(std::string_view(ep.path) == "/mqtt");

  // Custom IPv4, port, and multi-segment path + valid percent encoding
  CHECK(parseMqttWssUri("wss://192.168.2.115:18444/edge/v1%2Fmqtt", ep) == Error::Ok);
  CHECK(std::string_view(ep.host) == "192.168.2.115");
  CHECK(ep.port == 18444U);
  CHECK(std::string_view(ep.path) == "/edge/v1%2Fmqtt");

  // Explicit root "/" path and max port 65535
  CHECK(parseMqttWssUri("wss://broker.example.com:65535/", ep) == Error::Ok);
  CHECK(std::string_view(ep.host) == "broker.example.com");
  CHECK(ep.port == 65535U);
  CHECK(std::string_view(ep.path) == "/");

  // Exact boundary lengths: host == kMaxHostBytes, path == kMaxWebsocketPathBytes
  const std::string maxHost(kMaxHostBytes, 'a');
  const std::string maxPath = "/" + std::string(kMaxWebsocketPathBytes - 1U, 'p');
  CHECK(parseMqttWssUri("wss://" + maxHost + maxPath, ep) == Error::Ok);
  CHECK(std::string_view(ep.host) == maxHost);
  CHECK(std::string_view(ep.path) == maxPath);

  // Negatives: wrong schemes (never downgrade ws:// or accept uppercase WSS://)
  const char* const badUris[] = {
      "",
      "ws://mqtt.example.thingslink.io/mqtt",
      "WSS://mqtt.example.thingslink.io/mqtt",
      "Wss://mqtt.example.thingslink.io/mqtt",
      "mqtts://mqtt.example.thingslink.io:8883",
      "https://mqtt.example.thingslink.io/mqtt",
      "wss://",
      "wss:///mqtt",
      "wss://:443/mqtt",
      "wss://mqtt.example.thingslink.io:/mqtt",
      "wss://mqtt.example.thingslink.io:",
      "wss://mqtt.example.thingslink.io:0/mqtt",
      "wss://mqtt.example.thingslink.io:0443/mqtt",
      "wss://mqtt.example.thingslink.io:65536/mqtt",
      "wss://mqtt.example.thingslink.io:99999/mqtt",
      "wss://mqtt.example.thingslink.io:abc/mqtt",
      "wss://mqtt.example.thingslink.io:+443/mqtt",
      "wss://mqtt.example.thingslink.io:-1/mqtt",
      "wss://mqtt.example.thingslink.io:443:80/mqtt",
      "wss://user:pass@mqtt.example.thingslink.io/mqtt",
      "wss://user@mqtt.example.thingslink.io/mqtt",
      "wss://mqtt.example.thingslink.io/mqtt?foo=bar",
      "wss://mqtt.example.thingslink.io/mqtt#frag",
      "wss://mqtt.example.thingslink.io\\mqtt",
      "wss://mqtt.example.thingslink.io/mq\\tt",
      "wss://mqtt.example.thingslink.io/mqtt ",
      " wss://mqtt.example.thingslink.io/mqtt",
      "wss://mqtt.example.thingslink.io/mq\ttt",
      "wss://mqtt.example.thingslink.io/mqtt\r\n",
      "wss://mqtt.example.thingslink.io/mqtt\n",
      "wss://mqtt.example.thingslink.io/mqtt\x7f",
      "wss://mqtt.example.thingslink.io/mqtt\x80",
      "wss://mqtt.example.thingslink.io/mqtt%00",
      "wss://mqtt.example.thingslink.io/mqtt%0a",
      "wss://mqtt.example.thingslink.io/mqtt%0D",
      "wss://mqtt.example.thingslink.io/mqtt%1f",
      "wss://mqtt.example.thingslink.io/mqtt%7f",
      "wss://mqtt.example.thingslink.io/mqtt%80",
      "wss://mqtt.example.thingslink.io/mqtt%",
      "wss://mqtt.example.thingslink.io/mqtt%2",
      "wss://mqtt.example.thingslink.io/mqtt%ZZ",
      "wss://bad%20host/mqtt",
  };
  for (const char* bad : badUris) {
    CHECK(parseMqttWssUri(bad, ep) != Error::Ok);
    CHECK(ep.host[0] == '\0');
    CHECK(ep.path[0] == '\0');
  }

  // Embedded NUL byte
  const std::string nulUri("wss://mqtt.example.thingslink.io/mq\0tt", 38);
  CHECK(parseMqttWssUri(nulUri, ep) == Error::InvalidArgument);

  // Overlong host and overlong path
  const std::string tooLongHost(kMaxHostBytes + 1U, 'a');
  CHECK(parseMqttWssUri("wss://" + tooLongHost + "/mqtt", ep) == Error::TooLarge);
  const std::string tooLongPath = "/" + std::string(kMaxWebsocketPathBytes, 'p');
  CHECK(parseMqttWssUri("wss://mqtt.example.thingslink.io" + tooLongPath, ep) == Error::TooLarge);

  // validateMqttConnectConfig checks
  MqttConnectConfig cfg{};
  cfg.host = kHost;
  cfg.port = kDefaultMqttTlsPort;
  cfg.clientId = "tl-esp-proj_1-dev_01";
  cfg.username = kAccessToken;
  cfg.password = kProjectKey;
  cfg.useTls = true;
  CHECK(validateMqttConnectConfig(cfg) == Error::Ok);

  // WSS with TLS enabled: nullptr, empty, and explicit valid path all pass
  cfg.transportMode = TransportMode::MqttWss;
  cfg.port = kDefaultMqttWssPort;
  cfg.websocketPath = nullptr;
  CHECK(validateMqttConnectConfig(cfg) == Error::Ok);
  cfg.websocketPath = "";
  CHECK(validateMqttConnectConfig(cfg) == Error::Ok);
  cfg.websocketPath = "/mqtt";
  CHECK(validateMqttConnectConfig(cfg) == Error::Ok);

  // WSS with useTls=false MUST be rejected (never downgrade to ws://)
  cfg.useTls = false;
  CHECK(validateMqttConnectConfig(cfg) == Error::TlsFailed);
  cfg.useTls = true;

  // WSS with invalid paths MUST be rejected
  cfg.websocketPath = "mqtt";
  CHECK(validateMqttConnectConfig(cfg) == Error::InvalidArgument);
  cfg.websocketPath = "/mqtt?x=1";
  CHECK(validateMqttConnectConfig(cfg) == Error::InvalidArgument);
  cfg.websocketPath = "/mqtt#frag";
  CHECK(validateMqttConnectConfig(cfg) == Error::InvalidArgument);
  cfg.websocketPath = "/mqtt%0a";
  CHECK(validateMqttConnectConfig(cfg) == Error::InvalidArgument);
  cfg.websocketPath = tooLongPath.c_str();
  CHECK(validateMqttConnectConfig(cfg) == Error::InvalidArgument);
}

void testThingsLinkMqttWssStateMachine() {
  FakePlatform plat;
  MockMqttTransport transport;
  ThingsLinkMQTT client(&transport, plat.hooks());

  // 1. Default mode is MqttTls on 8883
  CHECK(client.transportMode() == TransportMode::MqttTls);
  CHECK(client.websocketPath().empty());
  CHECK(client.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
  driveToReady(client, transport, plat);
  CHECK(transport.lastTransportMode == TransportMode::MqttTls);
  CHECK(transport.lastPort == kDefaultMqttTlsPort);
  CHECK(transport.lastWebsocketPath.empty());
  CHECK(transport.lastUseTls);

  // 2. Live switch while Ready via configureMqttWssEndpoint() disconnects and reconnects via WSS
  int disconnectCount = 0;
  client.onDisconnect([](void* ctx) { ++(*static_cast<int*>(ctx)); }, &disconnectCount);
  const int discBefore = transport.disconnectCalls;
  CHECK(client.configureMqttWssEndpoint("wss://wss.thingslink.io:8443/custom") == Error::Ok);
  CHECK(transport.disconnectCalls == discBefore + 1);
  CHECK(disconnectCount == 1);
  CHECK(!client.isMqttConnected());
  CHECK(!client.isTimeSynced());
  CHECK(client.state() == ConnectionState::Idle);
  CHECK(client.transportMode() == TransportMode::MqttWss);
  CHECK(client.websocketPath() == "/custom");

  driveToReady(client, transport, plat);
  CHECK(transport.lastHost == "wss.thingslink.io");
  CHECK(transport.lastPort == 8443U);
  CHECK(transport.lastTransportMode == TransportMode::MqttWss);
  CHECK(transport.lastWebsocketPath == "/custom");
  CHECK(transport.lastUseTls);

  // 3. Invalid URI while Ready is rejected atomically without disturbing active WSS session
  const int discBeforeBad = transport.disconnectCalls;
  CHECK(client.configureMqttWssEndpoint("ws://evil.example/mqtt") == Error::InvalidArgument);
  CHECK(transport.disconnectCalls == discBeforeBad);
  CHECK(client.isReady());
  CHECK(client.transportMode() == TransportMode::MqttWss);
  CHECK(client.websocketPath() == "/custom");

  // 4. allowPlaintextTcp=true MUST NEVER downgrade WSS to plaintext ws://
  client.allowInsecureDevelopment(/*allowInsecureTls=*/false, /*allowPlaintextTcp=*/true);
  CHECK(client.reconnect() == Error::Ok);
  driveToReady(client, transport, plat);
  CHECK(transport.lastTransportMode == TransportMode::MqttWss);
  CHECK(transport.lastHost == "wss.thingslink.io");
  CHECK(transport.lastPort == 8443U);
  CHECK(transport.lastWebsocketPath == "/custom");
  CHECK(transport.lastUseTls);

  // 5. Credential rotation preserves WSS transport & path
  CHECK(client.updateCredentials(kAccessToken2, kProjectKey) == Error::Ok);
  driveToReady(client, transport, plat);
  CHECK(transport.lastTransportMode == TransportMode::MqttWss);
  CHECK(transport.lastHost == "wss.thingslink.io");
  CHECK(transport.lastPort == 8443U);
  CHECK(transport.lastWebsocketPath == "/custom");
  CHECK(transport.lastUseTls);

  // 6. setTransportMode() with empty path defaults to "/mqtt", invalid path rejected
  CHECK(client.setTransportMode(TransportMode::MqttWss, "no_leading_slash") ==
        Error::InvalidArgument);
  CHECK(client.websocketPath() == "/custom");
  CHECK(client.setTransportMode(TransportMode::MqttWss, "") == Error::Ok);
  CHECK(client.websocketPath() == "/mqtt");
  driveToReady(client, transport, plat);
  CHECK(transport.lastTransportMode == TransportMode::MqttWss);
  CHECK(transport.lastWebsocketPath == "/mqtt");
  CHECK(transport.lastUseTls);

  // 7. Switching back to MqttTls clears websocketPath and honors allowPlaintextTcp on MQTTS
  CHECK(client.setTransportMode(TransportMode::MqttTls) == Error::Ok);
  CHECK(client.transportMode() == TransportMode::MqttTls);
  CHECK(client.websocketPath().empty());
  client.loop();
  CHECK(transport.lastTransportMode == TransportMode::MqttTls);
  CHECK(transport.lastWebsocketPath.empty());
  CHECK(!transport.lastUseTls);  // allowPlaintextTcp=true applies only to MqttTls

  // 8. Composable with Project Certificate provisioning mode
  client.allowInsecureDevelopment(false, false);
  CHECK(client.configureProjectCertificate(kHost, "https://api.thingslink.io", kProjectKey,
                                           kDeviceKey) == Error::Ok);
  CHECK(client.configureMqttWssEndpoint("wss://prov-wss.thingslink.io") == Error::Ok);
  CHECK(client.state() == ConnectionState::ProvisioningCredentials);
  CHECK(client.transportMode() == TransportMode::MqttWss);
  CHECK(client.websocketPath() == "/mqtt");

  // 9. Regression: monotonic clock advancing inside transport.poll() (e.g. during Serial logging
  //    in onTimeSynced/onReady) MUST NOT cause loop() to demote Ready back to TimeSyncing!
  {
    FakePlatform clockPlat;
    MockMqttTransport tr;
    ThingsLinkMQTT c(&tr, clockPlat.hooks());
    CHECK(c.configureV2Credentials(kHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
    CHECK(c.configureMqttWssEndpoint("wss://wss.thingslink.io/mqtt") == Error::Ok);
    c.loop();
    const std::size_t subStart = tr.subscribed.size();
    tr.pushEvent(TransportEventType::Connected);
    clockPlat.nowMs += 10;
    c.loop();
    for (std::size_t i = 0; i < 4; ++i) {
      tr.pushEvent(TransportEventType::Subscribed, tr.subscribed[subStart + i].packetId, 1U);
    }
    clockPlat.nowMs += 10;
    c.loop();
    const std::string nonce = extractJsonStringField(tr.published.back().payload, "requestId");

    // Advance monotonic clock inside onTimeSynced callback (simulating 1ms tick crossing during poll)
    c.onTimeSynced([](void* ctx) { static_cast<FakePlatform*>(ctx)->nowMs += 2; }, &clockPlat);
    // Also advance monotonic clock before transport delivers the TimeReply inside the same loop()
    tr.pushEvent(TransportEventType::Published, 999);
    tr.pushMessage("tc/v1/proj_1/dev_01/down/time/reply",
                   "{\"requestId\":\"" + nonce + "\",\"serverTimeMs\":" +
                       std::to_string(kBaseServerUtcMs) + ",\"resolutionMs\":1}");
    // Force getMonotonicMs() to advance inside poll via onTimeSynced/logging hook
    struct TickAdvancer {
      FakePlatform* p;
      static std::uint64_t tick(void* ctx) noexcept {
        auto* self = static_cast<TickAdvancer*>(ctx);
        return ++self->p->nowMs;
      }
    } adv{&clockPlat};
    PlatformHooks tickingHooks = clockPlat.hooks();
    tickingHooks.monotonicMs = &TickAdvancer::tick;
    tickingHooks.ctx = &adv;
    // Restore original hooks for wifi/random, only monotonicMs ticks +1 per call
    tickingHooks.fillRandom = [](std::uint8_t* b, std::size_t l, void* ctx) noexcept {
      return FakePlatform::fillRandom(b, l, static_cast<TickAdvancer*>(ctx)->p);
    };
    tickingHooks.wifiIsConnected = [](void* ctx) noexcept {
      return FakePlatform::wifiIsConnected(static_cast<TickAdvancer*>(ctx)->p);
    };
    tickingHooks.log = [](LogLevel lv, const char* m, void* ctx) noexcept {
      FakePlatform::log(lv, m, static_cast<TickAdvancer*>(ctx)->p);
    };
    c.setPlatformHooks(tickingHooks);

    c.loop();
    CHECK(c.state() == ConnectionState::Ready);
    CHECK(c.isReady());
    CHECK(c.isTimeSynced());
  }
}

}  // namespace

int main() {
  testTransportHelpers();
  testCredentialsAndTlsDefaults();
  testWifiManagedAndExternal();
  testSubackEnforcementAndReadyFlow();
  testClockGatingRuntimeLogAndTimeRenewal();
  testBackoffAndFatalAuthTlsHalt();
  testBusinessApisAndDataStreams();
  testCommandAndPropertySetDedupRing();
  testDelayedTasks();
  testZeroSecretLoggingAudit();
  testWifiFlapPreservesBackoffAndWatchdogs();
  testIdentityBrokerIsolationAndSetTransportReset();
  testWssUriParsingAndValidation();
  testThingsLinkMqttWssStateMachine();

  std::printf("[SUITE] test_mqtt_client: passed=%d failed=%d\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
