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
    std::fprintf(stderr, "FAIL test_storage_and_cert.cpp:%d: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

using namespace thingslink::esp;

constexpr char kMqttHost[] = "mqtt.thingslink.io";
constexpr char kApiHttps[] = "https://api.thingslink.io";
constexpr char kApiHttpsPrefixed[] = "https://api.thingslink.io:8443/gateway/";
constexpr char kApiHttp[] = "http://192.168.1.50:8080/api";
constexpr char kProjectCode[] = "proj_1";
constexpr char kProjectKey[] =
    "tlp1.proj_1.AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAE";
constexpr char kProjectKeyOtherProj[] =
    "tlp1.proj_2.zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzI";
constexpr char kAccessToken[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr char kAccessToken2[] =
    "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
constexpr char kProductKey[] = "thermostat_v1";
constexpr char kProductId[] = "acme.thermostat-v1";
constexpr char kProductSecret[] = "ProdSecret_0123456789abcdef_XYZ!@#998877";
constexpr char kDeviceKey[] = "dev_sn_001";
constexpr char kProtocolDeviceKey[] = "proto_dev_999";
constexpr std::uint64_t kServerUtcMs = 1788165000000ULL;

// --- Mock Storage ---

class MockCredentialStorage final : public ICredentialStorage {
 public:
  bool hasData{false};
  std::vector<std::uint8_t> blob;
  bool failSave{false};
  bool failClear{false};
  bool keepDataAfterClear{false};
  bool corruptOnReadBack{false};
  int loadCalls{0};
  int saveCalls{0};
  int clearCalls{0};

  StorageReadStatus loadBlob(std::uint8_t* outBuf,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept override {
    ++loadCalls;
    outLen = 0;
    if (!hasData) {
      return StorageReadStatus::NotFound;
    }
    if (outBuf == nullptr || outCap < blob.size()) {
      return StorageReadStatus::Error;
    }
    std::memcpy(outBuf, blob.data(), blob.size());
    if (corruptOnReadBack && blob.size() > 20) {
      outBuf[20] ^= 0x01U;  // Silent single-bit corruption on flash read-back.
    }
    outLen = blob.size();
    return StorageReadStatus::Found;
  }

  Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept override {
    ++saveCalls;
    if (failSave) {
      return Error::StorageFailed;
    }
    blob.assign(data, data + len);
    hasData = true;
    return Error::Ok;
  }

  Error clearBlob() noexcept override {
    ++clearCalls;
    if (failClear) {
      return Error::StorageFailed;
    }
    if (!keepDataAfterClear) {
      blob.clear();
      hasData = false;
    }
    return Error::Ok;
  }
};

// --- Mock HTTP Transport ---

struct RecordedHttpRequest {
  std::string url;
  std::string projectKeyHeader;
  std::string body;
  bool useTls{true};
  bool allowInsecureSkipVerify{false};
  const char* caCertPem{nullptr};
};

struct QueuedHttpReply {
  Error transportErr{Error::Ok};
  int statusCode{200};
  bool truncated{false};
  std::string body;
};

class MockHttpTransport final : public IHttpTransport {
 public:
  std::vector<RecordedHttpRequest> requests;
  std::deque<QueuedHttpReply> replies;

  void pushReply(int statusCode, std::string body, bool truncated = false) {
    QueuedHttpReply r{};
    r.transportErr = Error::Ok;
    r.statusCode = statusCode;
    r.truncated = truncated;
    r.body = std::move(body);
    replies.push_back(std::move(r));
  }

  void pushError(Error err) {
    QueuedHttpReply r{};
    r.transportErr = err;
    replies.push_back(std::move(r));
  }

  Error postJson(const HttpPostRequest& req, HttpPostResponse& resp) noexcept override {
    resp.clear();
    RecordedHttpRequest rec{};
    rec.url = req.url;
    rec.projectKeyHeader = req.projectKeyHeader;
    rec.body.assign(req.body, req.bodyLen);
    rec.useTls = req.useTls;
    rec.allowInsecureSkipVerify = req.allowInsecureSkipVerify;
    rec.caCertPem = req.caCertPem;
    requests.push_back(std::move(rec));

    if (replies.empty()) {
      return Error::TransportFailed;
    }
    QueuedHttpReply next = std::move(replies.front());
    replies.pop_front();
    if (next.transportErr != Error::Ok) {
      return next.transportErr;
    }
    resp.statusCode = next.statusCode;
    resp.truncated = next.truncated;
    const std::size_t copyLen =
        (next.body.size() <= kMaxHttpResponseBytes) ? next.body.size() : kMaxHttpResponseBytes;
    if (copyLen > 0) {
      std::memcpy(resp.body, next.body.data(), copyLen);
    }
    resp.body[copyLen] = '\0';
    resp.bodyLen = copyLen;
    return Error::Ok;
  }
};

// --- Mock MQTT Transport & Platform Hooks ---

struct MockPlatform {
  std::uint64_t nowMs{1000};
  std::uint32_t rng{0x2468ACE1U};
  bool wifiConnected{true};
  std::string derivedDeviceKey{"esp32_A1B2C3D4E5F6"};
  bool failDerive{false};
  std::vector<std::string> logs;

  static std::uint64_t monotonicMs(void* ctx) noexcept {
    return static_cast<MockPlatform*>(ctx)->nowMs;
  }

  static bool fillRandom(std::uint8_t* buf, std::size_t len, void* ctx) noexcept {
    auto* self = static_cast<MockPlatform*>(ctx);
    for (std::size_t i = 0; i < len; ++i) {
      std::uint32_t x = self->rng;
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      self->rng = x;
      buf[i] = static_cast<std::uint8_t>(x & 0xFFU);
    }
    return true;
  }

  static bool wifiIsConnected(void* ctx) noexcept {
    return static_cast<MockPlatform*>(ctx)->wifiConnected;
  }

  static void log(LogLevel, const char* msg, void* ctx) noexcept {
    if (msg != nullptr) {
      static_cast<MockPlatform*>(ctx)->logs.emplace_back(msg);
    }
  }

  static bool deriveDeviceKey(char* outBuf, std::size_t outCap, void* ctx) noexcept {
    auto* self = static_cast<MockPlatform*>(ctx);
    if (self->failDerive || outBuf == nullptr || outCap <= self->derivedDeviceKey.size()) {
      return false;
    }
    std::memcpy(outBuf, self->derivedDeviceKey.data(), self->derivedDeviceKey.size() + 1);
    return true;
  }

  PlatformHooks hooks() noexcept {
    PlatformHooks h{};
    h.monotonicMs = &MockPlatform::monotonicMs;
    h.fillRandom = &MockPlatform::fillRandom;
    h.wifiIsConnected = &MockPlatform::wifiIsConnected;
    h.log = &MockPlatform::log;
    h.deriveDeviceKey = &MockPlatform::deriveDeviceKey;
    h.ctx = this;
    return h;
  }
};

struct QueuedMqttEvent {
  TransportEventType type{TransportEventType::Disconnected};
  int packetId{0};
  std::uint8_t grantedQos{1};
  std::string topic;
  std::string payload;
};

class MockMqttTransport final : public IMqttTransport {
 public:
  int connectCalls{0};
  int nextPacketId{1};
  bool connected{false};
  std::string lastHost;
  std::uint16_t lastPort{0};
  std::string lastClientId;
  std::string lastUsername;
  std::string lastPassword;
  std::vector<std::pair<std::string, int>> subscribed;
  std::vector<std::pair<std::string, std::string>> published;
  std::deque<QueuedMqttEvent> events;

  Error connect(const MqttConnectConfig& cfg) noexcept override {
    ++connectCalls;
    lastHost = cfg.host ? cfg.host : "";
    lastPort = cfg.port;
    lastClientId = cfg.clientId ? cfg.clientId : "";
    lastUsername = cfg.username ? cfg.username : "";
    lastPassword = cfg.password ? cfg.password : "";
    return Error::Ok;
  }

  void disconnect() noexcept override { connected = false; }
  bool isConnected() const noexcept override { return connected; }

  Error publish(std::string_view topic,
                const std::uint8_t* payload,
                std::size_t len,
                std::uint8_t,
                bool,
                int* outPacketId) noexcept override {
    if (!connected) {
      return Error::NotConnected;
    }
    const int pkt = nextPacketId++;
    std::string body;
    if (payload != nullptr && len > 0) {
      body.assign(reinterpret_cast<const char*>(payload), len);
    }
    published.emplace_back(std::string(topic), std::move(body));
    if (outPacketId != nullptr) {
      *outPacketId = pkt;
    }
    return Error::Ok;
  }

  Error subscribe(std::string_view topic,
                  std::uint8_t,
                  int* outPacketId) noexcept override {
    if (!connected) {
      return Error::NotConnected;
    }
    const int pkt = nextPacketId++;
    subscribed.emplace_back(std::string(topic), pkt);
    if (outPacketId != nullptr) {
      *outPacketId = pkt;
    }
    return Error::Ok;
  }

  Error unsubscribe(std::string_view, int* outPacketId) noexcept override {
    if (!connected) {
      return Error::NotConnected;
    }
    if (outPacketId != nullptr) {
      *outPacketId = nextPacketId++;
    }
    return Error::Ok;
  }

  void poll(TransportEventCallback cb, void* ctx) noexcept override {
    while (!events.empty()) {
      QueuedMqttEvent q = std::move(events.front());
      events.pop_front();
      if (q.type == TransportEventType::Connected) {
        connected = true;
      } else if (q.type == TransportEventType::Disconnected) {
        connected = false;
      }
      if (cb != nullptr) {
        TransportEvent ev{};
        ev.type = q.type;
        ev.packetId = q.packetId;
        ev.grantedQos = q.grantedQos;
        ev.topic = q.topic;
        ev.payload = reinterpret_cast<const std::uint8_t*>(q.payload.data());
        ev.payloadLen = q.payload.size();
        cb(ev, ctx);
      }
    }
  }

  void pushEvent(TransportEventType type, int pktId = 0, std::uint8_t qos = 1) {
    QueuedMqttEvent q{};
    q.type = type;
    q.packetId = pktId;
    q.grantedQos = qos;
    events.push_back(std::move(q));
  }

  void pushMessage(std::string_view topic, std::string_view payload) {
    QueuedMqttEvent q{};
    q.type = TransportEventType::Message;
    q.topic.assign(topic.data(), topic.size());
    q.payload.assign(payload.data(), payload.size());
    events.push_back(std::move(q));
  }
};

std::string extractJsonStr(const std::string& json, const std::string& key) {
  const std::string needle = "\"" + key + "\":\"";
  const std::size_t pos = json.find(needle);
  if (pos == std::string::npos) {
    return "";
  }
  const std::size_t start = pos + needle.size();
  const std::size_t end = json.find('"', start);
  return (end == std::string::npos) ? "" : json.substr(start, end - start);
}

void finishMqttToReady(ThingsLinkMQTT& client,
                       MockMqttTransport& mqtt,
                       MockPlatform& plat,
                       std::string_view projCode,
                       std::string_view devKey) {
  CHECK(client.state() == ConnectionState::MqttConnecting);
  const std::size_t subBase = mqtt.subscribed.size();
  mqtt.pushEvent(TransportEventType::Connected);
  plat.nowMs += 10;
  client.loop();
  CHECK(client.state() == ConnectionState::Subscribing);
  CHECK(mqtt.subscribed.size() >= subBase + 4);

  for (std::size_t i = 0; i < 4; ++i) {
    mqtt.pushEvent(TransportEventType::Subscribed, mqtt.subscribed[subBase + i].second, 1U);
  }
  plat.nowMs += 10;
  client.loop();
  CHECK(client.state() == ConnectionState::TimeSyncing);

  const std::string nonce = extractJsonStr(mqtt.published.back().second, "requestId");
  CHECK(isValidHex32(nonce));
  const std::string timeTopic =
      "tc/v1/" + std::string(projCode) + "/" + std::string(devKey) + "/down/time/reply";
  mqtt.pushMessage(timeTopic,
                   "{\"requestId\":\"" + nonce + "\",\"serverTimeMs\":" +
                       std::to_string(kServerUtcMs) + ",\"resolutionMs\":1}");
  plat.nowMs += 20;
  client.loop();
  CHECK(client.state() == ConnectionState::Ready);
  CHECK(client.isReady());
}

// --- Test 1: Storage BLOB codec, CRC32, read-back verification, CallbackCredentialStorage ---

void testStorageBlobAndReadBackVerification() {
  // V2 roundtrip
  StoredCredentials v2;
  v2.authMode = StoredCredentials::kAuthModeV2;
  std::memcpy(v2.projectCode, kProjectCode, sizeof(kProjectCode));
  std::memcpy(v2.deviceKey, kDeviceKey, sizeof(kDeviceKey));
  std::memcpy(v2.accessToken, kAccessToken, sizeof(kAccessToken));
  std::memcpy(v2.projectKey, kProjectKey, sizeof(kProjectKey));

  std::uint8_t blob[kCredentialsBlobBytes]{};
  std::size_t blobLen = 0;
  CHECK(encodeCredentialsBlob(v2, blob, sizeof(blob), blobLen) == Error::Ok);
  CHECK(blobLen == kCredentialsBlobBytes);

  StoredCredentials decoded;
  CHECK(decodeCredentialsBlob(blob, blobLen, decoded) == Error::Ok);
  CHECK(decoded.authMode == StoredCredentials::kAuthModeV2);
  CHECK(std::string_view(decoded.projectCode) == kProjectCode);
  CHECK(std::string_view(decoded.deviceKey) == kDeviceKey);
  CHECK(std::string_view(decoded.accessToken) == kAccessToken);
  CHECK(std::string_view(decoded.projectKey) == kProjectKey);

  // Legacy roundtrip
  StoredCredentials legacy;
  legacy.authMode = StoredCredentials::kAuthModeLegacy;
  std::memcpy(legacy.projectCode, kProjectCode, sizeof(kProjectCode));
  std::memcpy(legacy.deviceKey, kDeviceKey, sizeof(kDeviceKey));
  std::memcpy(legacy.accessToken, kAccessToken, sizeof(kAccessToken));
  CHECK(encodeCredentialsBlob(legacy, blob, sizeof(blob), blobLen) == Error::Ok);
  CHECK(decodeCredentialsBlob(blob, blobLen, decoded) == Error::Ok);
  CHECK(decoded.authMode == StoredCredentials::kAuthModeLegacy);
  CHECK(decoded.projectKey[0] == '\0');

  // Negative BLOB corruption checks: CRC flip, truncated, oversized, bad magic, bad version
  CHECK(encodeCredentialsBlob(v2, blob, sizeof(blob), blobLen) == Error::Ok);
  std::uint8_t badBlob[kCredentialsBlobBytes + 1]{};
  std::memcpy(badBlob, blob, kCredentialsBlobBytes);
  badBlob[150] ^= 0x80U;  // Flip bit inside accessToken
  CHECK(decodeCredentialsBlob(badBlob, kCredentialsBlobBytes, decoded) == Error::InvalidMessage);
  CHECK(decoded.accessToken[0] == '\0' && decoded.authMode == 0);

  CHECK(decodeCredentialsBlob(blob, kCredentialsBlobBytes - 1, decoded) == Error::InvalidMessage);
  CHECK(decodeCredentialsBlob(badBlob, kCredentialsBlobBytes + 1, decoded) == Error::InvalidMessage);

  std::memcpy(badBlob, blob, kCredentialsBlobBytes);
  badBlob[0] = 'X';
  CHECK(decodeCredentialsBlob(badBlob, kCredentialsBlobBytes, decoded) == Error::InvalidMessage);

  std::memcpy(badBlob, blob, kCredentialsBlobBytes);
  badBlob[4] = 2U;  // Wrong version
  CHECK(decodeCredentialsBlob(badBlob, kCredentialsBlobBytes, decoded) == Error::InvalidVersion);

  // V2 projectKey projectCode mismatch rejected on encode
  StoredCredentials mismatch = v2;
  std::memcpy(mismatch.projectKey, kProjectKeyOtherProj, sizeof(kProjectKeyOtherProj));
  CHECK(encodeCredentialsBlob(mismatch, blob, sizeof(blob), blobLen) == Error::InvalidCredentials);

  // Invalid access token rejected
  StoredCredentials badTok = v2;
  badTok.accessToken[0] = 'Z';
  CHECK(encodeCredentialsBlob(badTok, blob, sizeof(blob), blobLen) == Error::InvalidCredentials);

  // High-level ThingsLinkStorage::save / load / clear with read-back verification
  MockCredentialStorage store;
  CHECK(ThingsLinkStorage::load(store, decoded) == StorageReadStatus::NotFound);
  CHECK(ThingsLinkStorage::save(store, v2) == Error::Ok);
  CHECK(store.saveCalls == 1 && store.loadCalls == 2);  // 1 initial NotFound + 1 save read-back
  CHECK(ThingsLinkStorage::load(store, decoded) == StorageReadStatus::Found);
  CHECK(std::string_view(decoded.accessToken) == kAccessToken);

  // Write failure rejected
  store.failSave = true;
  CHECK(ThingsLinkStorage::save(store, v2) == Error::StorageFailed);
  store.failSave = false;

  // Silent single-bit corruption during read-back MUST make save() return Error::StorageFailed!
  store.corruptOnReadBack = true;
  CHECK(ThingsLinkStorage::save(store, v2) == Error::StorageFailed);
  store.corruptOnReadBack = false;

  // Clear confirms NotFound on read-back; lingering data after clear fails!
  store.keepDataAfterClear = true;
  CHECK(ThingsLinkStorage::clear(store) == Error::StorageFailed);
  store.keepDataAfterClear = false;
  CHECK(ThingsLinkStorage::clear(store) == Error::Ok);
  CHECK(ThingsLinkStorage::load(store, decoded) == StorageReadStatus::NotFound);

  // CallbackCredentialStorage roundtrip
  CallbackCredentialStorage cbStore(
      [](std::uint8_t* outBuf, std::size_t outCap, std::size_t* outLen, void* ctx) noexcept {
        std::size_t len = 0;
        const auto st = static_cast<MockCredentialStorage*>(ctx)->loadBlob(outBuf, outCap, len);
        if (outLen != nullptr) {
          *outLen = len;
        }
        return st;
      },
      [](const std::uint8_t* data, std::size_t len, void* ctx) noexcept {
        return static_cast<MockCredentialStorage*>(ctx)->saveBlob(data, len);
      },
      [](void* ctx) noexcept {
        return static_cast<MockCredentialStorage*>(ctx)->clearBlob();
      },
      &store);

  CHECK(ThingsLinkStorage::save(cbStore, legacy) == Error::Ok);
  CHECK(ThingsLinkStorage::load(cbStore, decoded) == StorageReadStatus::Found);
  CHECK(decoded.authMode == StoredCredentials::kAuthModeLegacy);
  CHECK(std::string_view(decoded.deviceKey) == kDeviceKey);
  CHECK(ThingsLinkStorage::clear(cbStore) == Error::Ok);
}

// --- Test 2: URL parsing, 3 request builders, strict JSON response parsers ---

void testUrlRequestsAndStrictResponseParsers() {
  ParsedHttpEndpoint ep{};
  CHECK(parseApiBaseUrl(kApiHttps, false, ep) == Error::Ok);
  CHECK(ep.useTls && ep.port == 443U && std::string_view(ep.host) == "api.thingslink.io" &&
        ep.basePath[0] == '\0');

  CHECK(parseApiBaseUrl(kApiHttpsPrefixed, false, ep) == Error::Ok);
  CHECK(ep.useTls && ep.port == 8443U && std::string_view(ep.host) == "api.thingslink.io" &&
        std::string_view(ep.basePath) == "/gateway");

  // Default rejects plaintext http:// with TlsFailed; dev mode allows it
  CHECK(parseApiBaseUrl(kApiHttp, false, ep) == Error::TlsFailed);
  CHECK(parseApiBaseUrl(kApiHttp, true, ep) == Error::Ok);
  CHECK(!ep.useTls && ep.port == 8080U && std::string_view(ep.host) == "192.168.1.50" &&
        std::string_view(ep.basePath) == "/api");

  // Reject query, fragment, userinfo, control/space, invalid port, bad scheme
  CHECK(parseApiBaseUrl("https://api.thingslink.io?x=1", false, ep) == Error::InvalidArgument);
  CHECK(parseApiBaseUrl("https://api.thingslink.io#frag", false, ep) == Error::InvalidArgument);
  CHECK(parseApiBaseUrl("https://user@api.thingslink.io", false, ep) == Error::InvalidArgument);
  CHECK(parseApiBaseUrl("https://api.thingslink.io:0", false, ep) == Error::InvalidArgument);
  CHECK(parseApiBaseUrl("https://api.thingslink.io:0443", false, ep) == Error::InvalidArgument);
  CHECK(parseApiBaseUrl("https://api.thingslink.io:70000", false, ep) == Error::InvalidArgument);
  CHECK(parseApiBaseUrl("ftp://api.thingslink.io", false, ep) == Error::InvalidArgument);

  // isValidProductSecret boundaries
  CHECK(isValidProductSecret(std::string(32, 'a')));
  CHECK(isValidProductSecret(std::string(512, 'Z')));
  CHECK(!isValidProductSecret(std::string(31, 'a')));
  CHECK(!isValidProductSecret(std::string(513, 'a')));
  CHECK(!isValidProductSecret(std::string(31, 'a') + "\n"));
  CHECK(!isValidProductSecret(std::string(31, 'a') + "\x7f"));

  // Request builder 1: POST /device/v1/certificate
  HttpPostRequest req;
  CHECK(buildCertificateRequest(kApiHttpsPrefixed, kProjectKey, kDeviceKey, "sensor_t1", "",
                                false, req) == Error::Ok);
  CHECK(std::string_view(req.url) == "https://api.thingslink.io:8443/gateway/device/v1/certificate");
  CHECK(std::string_view(req.projectKeyHeader) == kProjectKey);
  CHECK(std::string_view(req.body, req.bodyLen) ==
        "{\"device_key\":\"dev_sn_001\",\"type_key\":\"sensor_t1\"}");
  CHECK(std::string_view(req.body, req.bodyLen).find("customer_id") == std::string_view::npos);

  CHECK(buildCertificateRequest(kApiHttps, kProjectKey, kDeviceKey, "", kProductId,
                                false, req) == Error::Ok);
  CHECK(std::string_view(req.body, req.bodyLen) ==
        "{\"device_key\":\"dev_sn_001\",\"product_identifier\":\"acme.thermostat-v1\"}");

  // Mutually exclusive type_key & product_identifier rejected!
  CHECK(buildCertificateRequest(kApiHttps, kProjectKey, kDeviceKey, "t1", kProductId,
                                false, req) == Error::InvalidArgument);
  CHECK(req.projectKeyHeader[0] == '\0' && req.bodyLen == 0);

  // Request builder 2: POST /api/v1/emqx/register (NO Project-Key header, exact 4 camelCase fields)
  CHECK(buildProductRegisterRequest(kApiHttps, kProjectCode, kProductKey, kProductSecret,
                                    kDeviceKey, false, req) == Error::Ok);
  CHECK(std::string_view(req.url) == "https://api.thingslink.io/api/v1/emqx/register");
  CHECK(req.projectKeyHeader[0] == '\0');
  CHECK(std::string_view(req.body, req.bodyLen) ==
        std::string("{\"projectKey\":\"proj_1\",\"productKey\":\"thermostat_v1\",\"productSecret\":\"") +
            kProductSecret + "\",\"deviceKey\":\"dev_sn_001\"}");

  // Request builder 3: POST /api/v1/emqx/register-by-product-identifier
  CHECK(buildProductIdentifierRegisterRequest(kApiHttps, kProjectCode, kProductId, kProductSecret,
                                              kDeviceKey, false, req) == Error::Ok);
  CHECK(std::string_view(req.url) ==
        "https://api.thingslink.io/api/v1/emqx/register-by-product-identifier");
  CHECK(req.projectKeyHeader[0] == '\0');
  CHECK(std::string_view(req.body, req.bodyLen) ==
        std::string("{\"projectKey\":\"proj_1\",\"productIdentifier\":\"acme.thermostat-v1\",\"productSecret\":\"") +
            kProductSecret + "\",\"deviceKey\":\"dev_sn_001\"}");

  // Certificate response parser: 200 with distinct protocol_device_key
  CertificateResult certRes;
  const std::string certOkJson =
      std::string("{\"result\":1,\"message\":\"Device found\",\"device\":{\"id\":\"550e8400-e29b-41d4-a716-446655440000\",\"name\":\"Sensor A\",\"access_token\":\"") +
      kAccessToken + "\",\"protocol_device_key\":\"" + kProtocolDeviceKey + "\"}}";
  CHECK(parseCertificateResponse(200, certOkJson, certRes) == Error::Ok);
  CHECK(std::string_view(certRes.accessToken) == kAccessToken);
  CHECK(std::string_view(certRes.protocolDeviceKey) == kProtocolDeviceKey);
  CHECK(std::string_view(certRes.deviceName) == "Sensor A");

  // Reject duplicate JSON key (including \u-escaped duplicate), result:0, truncated, trailing tokens
  const std::string certDupJson =
      std::string("{\"result\":1,\"\\u0072esult\":1,\"device\":{\"access_token\":\"") +
      kAccessToken + "\",\"protocol_device_key\":\"" + kProtocolDeviceKey + "\"}}";
  CHECK(parseCertificateResponse(200, certDupJson, certRes) == Error::InvalidJson);
  CHECK(certRes.accessToken[0] == '\0');

  CHECK(parseCertificateResponse(200, "{\"result\":0,\"message\":\"denied\",\"errcode\":30042}",
                                 certRes) == Error::InvalidMessage);
  CHECK(certRes.backendErrorCode == 30042 && certRes.accessToken[0] == '\0');
  CHECK(parseCertificateResponse(200, certOkJson, true, certRes) == Error::TooLarge);
  CHECK(parseCertificateResponse(200, certOkJson + " trailing", certRes) == Error::InvalidJson);

  // HTTP status classification
  CHECK(parseCertificateResponse(429, "{\"result\":0,\"errcode\":10029}", certRes) ==
        Error::RateLimited);
  CHECK(certRes.backendErrorCode == 10029);
  CHECK(parseCertificateResponse(409, "{\"result\":0,\"errcode\":10009}", certRes) ==
        Error::Conflict);
  CHECK(parseCertificateResponse(403, "{\"result\":0,\"errcode\":10003}", certRes) ==
        Error::AuthRejected);
  CHECK(parseCertificateResponse(400, "{\"result\":0,\"errcode\":10001}", certRes) ==
        Error::InvalidArgument);
  CHECK(parseCertificateResponse(503, "", certRes) == Error::TransportFailed);

  // Registration response parser: strictly requires HTTP 201 (HTTP 200 MUST fail!)
  RegistrationResult regRes;
  const std::string regOkJson =
      std::string("{\"deviceId\":\"01993c89-7b21-7a31-8f90-aabbccddeeff\",\"deviceKey\":\"") +
      kDeviceKey + "\",\"accessToken\":\"" + kAccessToken + "\"}";
  CHECK(parseRegistrationResponse(200, regOkJson, regRes) == Error::InvalidMessage);
  CHECK(regRes.accessToken[0] == '\0');
  CHECK(parseRegistrationResponse(201, regOkJson, regRes) == Error::Ok);
  CHECK(std::string_view(regRes.deviceKey) == kDeviceKey);
  CHECK(std::string_view(regRes.accessToken) == kAccessToken);
  CHECK(parseRegistrationResponse(201, regOkJson, true, regRes) == Error::TooLarge);
  CHECK(parseRegistrationResponse(409, "{\"code\":30009}", regRes) == Error::Conflict);
  CHECK(regRes.backendErrorCode == 30009);
  CHECK(parseRegistrationResponse(429, "", regRes) == Error::RateLimited);

  CHECK(isRetryableProvisioningError(Error::RateLimited));
  CHECK(isRetryableProvisioningError(Error::TransportFailed));
  CHECK(!isRetryableProvisioningError(Error::Conflict));
  CHECK(!isRetryableProvisioningError(Error::AuthRejected));
  CHECK(!isRetryableProvisioningError(Error::TlsFailed));
  CHECK(!isRetryableProvisioningError(Error::StorageFailed));
}

// --- Test 3: End-to-end ProjectCertificate provisioning in ThingsLinkMQTT ---

void testProjectCertificateProvisioningFlow() {
  MockMqttTransport mqtt;
  MockHttpTransport http;
  MockCredentialStorage storage;
  MockPlatform plat;
  plat.wifiConnected = false;

  // Use C++17 prvalue static factory with empty deviceKey -> derived via hooks.deriveDeviceKey!
  ThingsLinkMQTT client = ThingsLinkMQTT::withProjectCertificate(
      kMqttHost, kApiHttps, kProjectKey, "", "sensor_v1");
  client.setTransport(&mqtt);
  client.setHttpTransport(&http);
  client.setCredentialStorage(&storage);
  client.setPlatformHooks(plat.hooks());
  client.enableDebuggingMessages(true);
  CHECK(client.provisioningMode() == ProvisioningMode::ProjectCertificate);

  // Queue: 429 (backoff 1s..1.2s) -> 500 (backoff 2s..2.4s) -> 200 returning distinct protocol_device_key
  http.pushReply(429, "{\"result\":0,\"errcode\":10429}");
  http.pushReply(500, "{\"result\":0,\"errcode\":10500}");
  http.pushReply(
      200,
      std::string("{\"result\":1,\"message\":\"Device found\",\"device\":{\"access_token\":\"") +
          kAccessToken + "\",\"protocol_device_key\":\"" + kProtocolDeviceKey + "\"}}");

  // While Wi-Fi is down: waits in WifiConnecting, ZERO HTTP calls.
  client.loop();
  CHECK(client.state() == ConnectionState::WifiConnecting);
  CHECK(http.requests.empty());

  // Wi-Fi comes up -> HTTP #1 gets 429 -> stays ProvisioningCredentials with backoff.
  plat.wifiConnected = true;
  plat.nowMs += 100;
  client.loop();
  CHECK(http.requests.size() == 1);
  CHECK(client.state() == ConnectionState::ProvisioningCredentials);
  CHECK(client.getLastError() == Error::RateLimited);
  // Request used auto-derived chip DeviceKey!
  CHECK(http.requests[0].body.find("\"device_key\":\"esp32_A1B2C3D4E5F6\"") != std::string::npos);

  // Before 1s backoff expires: no retry yet.
  plat.nowMs += 999;
  client.loop();
  CHECK(http.requests.size() == 1);

  // After 1.2s backoff: HTTP #2 gets 500 -> backs off 2s..2.4s.
  plat.nowMs += 201;
  client.loop();
  CHECK(http.requests.size() == 2);
  CHECK(client.state() == ConnectionState::ProvisioningCredentials);
  CHECK(client.getLastError() == Error::TransportFailed);

  // After 2.4s backoff: HTTP #3 gets 200 -> switches to V2 MQTT using authoritative protocol_device_key!
  plat.nowMs += 2400;
  client.loop();
  CHECK(http.requests.size() == 3);
  CHECK(mqtt.connectCalls == 1);
  CHECK(client.getDeviceKey() == kProtocolDeviceKey);
  CHECK(mqtt.lastUsername == kAccessToken);
  CHECK(mqtt.lastPassword == kProjectKey);
  CHECK(mqtt.lastClientId == std::string("tl-esp-proj_1-") + kProtocolDeviceKey);

  finishMqttToReady(client, mqtt, plat, kProjectCode, kProtocolDeviceKey);

  // Permanent 403 / 409 halts auto-retry permanently.
  {
    MockMqttTransport mqtt2;
    MockHttpTransport http2;
    MockPlatform plat2;
    Error observedErr = Error::Ok;
    ThingsLinkMQTT c2(&mqtt2, plat2.hooks());
    c2.setHttpTransport(&http2);
    c2.onError([](Error e, const char*, void* ctx) { *static_cast<Error*>(ctx) = e; }, &observedErr);
    CHECK(c2.configureProjectCertificate(kMqttHost, kApiHttps, kProjectKey, kDeviceKey) == Error::Ok);
    http2.pushReply(403, "{\"result\":0,\"errcode\":30003}");
    c2.loop();
    CHECK(c2.state() == ConnectionState::ProvisioningFailed);
    CHECK(observedErr == Error::AuthRejected);
    plat2.nowMs += 120000;
    c2.loop();
    CHECK(http2.requests.size() == 1);
    CHECK(mqtt2.connectCalls == 0);

    // Explicit reconnect() retries; 409 Conflict also halts permanently.
    http2.pushReply(409, "{\"result\":0,\"errcode\":30009}");
    CHECK(c2.reconnect() == Error::Ok);
    c2.loop();
    CHECK(c2.state() == ConnectionState::ProvisioningFailed);
    CHECK(observedErr == Error::Conflict);
    plat2.nowMs += 120000;
    c2.loop();
    CHECK(http2.requests.size() == 2);
  }

  // Zero-secret log check on ProjectCertificate flow
  CHECK(!plat.logs.empty());
  for (const auto& line : plat.logs) {
    CHECK(line.find(kProjectKey) == std::string::npos);
    CHECK(line.find("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAE") == std::string::npos);
    CHECK(line.find(kAccessToken) == std::string::npos);
    CHECK(line.find(std::string(kAccessToken).substr(0, 16)) == std::string::npos);
  }
}

// --- Test 4: End-to-end ProductSecret provisioning (persist-before-connect + warm boot cache) ---

void testProductSecretProvisioningAndWarmBoot() {
  // 4a. Without storage configured: MUST fail before making ANY HTTP call (protect one-time token!)
  {
    MockMqttTransport mqtt;
    MockHttpTransport http;
    MockPlatform plat;
    Error observedErr = Error::Ok;
    ThingsLinkMQTT client = ThingsLinkMQTT::withProductSecret(
        kMqttHost, kApiHttps, kProjectCode, kProductKey, kProductSecret, false, kDeviceKey);
    client.setTransport(&mqtt);
    client.setHttpTransport(&http);
    client.setPlatformHooks(plat.hooks());
    client.onError([](Error e, const char*, void* ctx) { *static_cast<Error*>(ctx) = e; },
                   &observedErr);

    client.loop();
    CHECK(client.state() == ConnectionState::ProvisioningFailed);
    CHECK(observedErr == Error::StorageFailed);
    CHECK(http.requests.empty());
    CHECK(mqtt.connectCalls == 0);
  }

  // 4b. Storage read-back bit-flip failure after HTTP 201: MUST halt in ProvisioningFailed,
  //     NEVER connect MQTT, NEVER retry registration!
  {
    MockMqttTransport mqtt;
    MockHttpTransport http;
    MockCredentialStorage storage;
    storage.corruptOnReadBack = true;
    MockPlatform plat;
    Error observedErr = Error::Ok;

    ThingsLinkMQTT client(&mqtt, plat.hooks());
    client.setHttpTransport(&http);
    client.setCredentialStorage(&storage);
    client.onError([](Error e, const char*, void* ctx) { *static_cast<Error*>(ctx) = e; },
                   &observedErr);
    CHECK(client.configureProductSecret(kMqttHost, kApiHttps, kProjectCode, kProductKey,
                                        kProductSecret, false, kDeviceKey) == Error::Ok);

    http.pushReply(201, std::string("{\"deviceKey\":\"") + kDeviceKey +
                            "\",\"accessToken\":\"" + kAccessToken + "\"}");
    client.loop();
    CHECK(http.requests.size() == 1);
    CHECK(client.state() == ConnectionState::ProvisioningFailed);
    CHECK(observedErr == Error::StorageFailed);
    CHECK(mqtt.connectCalls == 0);

    // Must NOT auto-retry registration even after long wait!
    plat.nowMs += 120000;
    client.loop();
    CHECK(http.requests.size() == 1);
    CHECK(mqtt.connectCalls == 0);
  }

  // 4c. Cold boot via /api/v1/emqx/register-by-product-identifier -> atomic persist -> Legacy MQTT Ready
  //     Then warm boot with SAME storage -> ZERO HTTP calls, direct Legacy MQTT connect!
  {
    MockCredentialStorage sharedStorage;
    MockPlatform plat;

    // Cold boot
    {
      MockMqttTransport mqtt;
      MockHttpTransport http;
      ThingsLinkMQTT cold = ThingsLinkMQTT::withProductSecret(
          kMqttHost, kApiHttps, kProjectCode, kProductId, kProductSecret, true, kDeviceKey);
      cold.setTransport(&mqtt);
      cold.setHttpTransport(&http);
      cold.setCredentialStorage(&sharedStorage);
      cold.setPlatformHooks(plat.hooks());
      cold.enableDebuggingMessages(true);

      http.pushReply(201, std::string("{\"deviceId\":\"01993c89-7b21-7a31-8f90-aabbccddeeff\",\"deviceKey\":\"") +
                              kDeviceKey + "\",\"accessToken\":\"" + kAccessToken2 + "\"}");
      cold.loop();
      CHECK(http.requests.size() == 1);
      CHECK(http.requests[0].url == "https://api.thingslink.io/api/v1/emqx/register-by-product-identifier");
      CHECK(http.requests[0].projectKeyHeader.empty());
      CHECK(sharedStorage.hasData);
      CHECK(mqtt.connectCalls == 1);
      CHECK(mqtt.lastUsername == std::string(kProjectCode) + "/" + kDeviceKey);
      CHECK(mqtt.lastPassword == kAccessToken2);

      finishMqttToReady(cold, mqtt, plat, kProjectCode, kDeviceKey);
    }

    // Warm boot: same storage -> ZERO HTTP calls, restores cached Legacy credentials directly!
    {
      MockMqttTransport mqttWarm;
      MockHttpTransport httpWarm;
      ThingsLinkMQTT warm = ThingsLinkMQTT::withProductSecret(
          kMqttHost, kApiHttps, kProjectCode, kProductId, kProductSecret, true, kDeviceKey);
      warm.setTransport(&mqttWarm);
      warm.setHttpTransport(&httpWarm);
      warm.setCredentialStorage(&sharedStorage);
      warm.setPlatformHooks(plat.hooks());
      warm.enableDebuggingMessages(true);

      warm.loop();
      CHECK(httpWarm.requests.empty());  // Zero HTTP calls on warm boot!
      CHECK(mqttWarm.connectCalls == 1);
      CHECK(mqttWarm.lastUsername == std::string(kProjectCode) + "/" + kDeviceKey);
      CHECK(mqttWarm.lastPassword == kAccessToken2);

      finishMqttToReady(warm, mqttWarm, plat, kProjectCode, kDeviceKey);
    }

    // Also test register (by productKey) + TLS failure halting in TlsFailed
    {
      MockMqttTransport mqttTls;
      MockHttpTransport httpTls;
      MockCredentialStorage emptyStorage;
      ThingsLinkMQTT c(&mqttTls, plat.hooks());
      c.setHttpTransport(&httpTls);
      c.setCredentialStorage(&emptyStorage);
      c.enableDebuggingMessages(true);
      CHECK(c.configureProductSecret(kMqttHost, kApiHttps, kProjectCode, kProductKey,
                                     kProductSecret, false, kDeviceKey) == Error::Ok);
      httpTls.pushError(Error::TlsFailed);
      c.loop();
      CHECK(httpTls.requests.size() == 1);
      CHECK(httpTls.requests[0].url == "https://api.thingslink.io/api/v1/emqx/register");
      CHECK(c.state() == ConnectionState::TlsFailed);
      plat.nowMs += 120000;
      c.loop();
      CHECK(httpTls.requests.size() == 1);
    }

    // Full zero-secret debug log audit across cold boot, warm boot, and TLS error!
    CHECK(!plat.logs.empty());
    const std::string secrets[] = {
        kProductSecret,
        std::string(kProductSecret).substr(0, 16),
        kAccessToken,
        kAccessToken2,
        std::string(kAccessToken2).substr(0, 16),
        kProjectKey,
    };
    for (const auto& line : plat.logs) {
      for (const auto& secret : secrets) {
        CHECK(line.find(secret) == std::string::npos);
      }
    }
  }
}

// --- Test 5: Plaintext http:// dev workflow + cached ProjectCertificate AuthRejected self-heal ---

void testDevPlaintextHttpAndCachedCertSelfHealing() {
  // 5a. withProjectCertificate + http:// WITHOUT allowInsecureDevelopment -> zero HTTP, TlsFailed!
  {
    MockMqttTransport mqtt;
    MockHttpTransport http;
    MockPlatform plat;
    Error observedErr = Error::Ok;

    ThingsLinkMQTT client = ThingsLinkMQTT::withProjectCertificate(
        kMqttHost, "http://192.168.1.50:8080", kProjectKey, kDeviceKey);
    CHECK(client.state() == ConnectionState::ProvisioningCredentials);
    client.setTransport(&mqtt);
    client.setHttpTransport(&http);
    client.setPlatformHooks(plat.hooks());
    client.onError([](Error e, const char*, void* ctx) { *static_cast<Error*>(ctx) = e; },
                   &observedErr);

    client.loop();
    CHECK(http.requests.empty());
    CHECK(client.state() == ConnectionState::TlsFailed);
    CHECK(observedErr == Error::TlsFailed);
    plat.nowMs += 120000;
    client.loop();
    CHECK(http.requests.empty());
    CHECK(mqtt.connectCalls == 0);
  }

  // 5b. withProjectCertificate + http:// WITH allowInsecureDevelopment(false, true) -> succeeds!
  {
    MockMqttTransport mqtt;
    MockHttpTransport http;
    MockPlatform plat;

    ThingsLinkMQTT client = ThingsLinkMQTT::withProjectCertificate(
        kMqttHost, "http://192.168.1.50:8080", kProjectKey, kDeviceKey);
    client.setTransport(&mqtt);
    client.setHttpTransport(&http);
    client.setPlatformHooks(plat.hooks());
    client.allowInsecureDevelopment(false, true);

    http.pushReply(
        200,
        std::string("{\"result\":1,\"message\":\"Device found\",\"device\":{\"access_token\":\"") +
            kAccessToken + "\",\"protocol_device_key\":\"" + kDeviceKey + "\"}}");
    client.loop();
    CHECK(http.requests.size() == 1);
    CHECK(http.requests[0].url == "http://192.168.1.50:8080/device/v1/certificate");
    CHECK(!http.requests[0].useTls);
    CHECK(mqtt.connectCalls == 1);
    finishMqttToReady(client, mqtt, plat, kProjectCode, kDeviceKey);
  }

  // 5c. Cached ProjectCertificate stale token -> AuthRejected -> one-shot self-heal refresh -> Ready!
  {
    MockMqttTransport mqtt;
    MockHttpTransport http;
    MockCredentialStorage storage;
    MockPlatform plat;
    int errorCallbacks = 0;

    // Pre-populate storage with stale token kAccessToken.
    StoredCredentials stale;
    stale.authMode = StoredCredentials::kAuthModeV2;
    std::memcpy(stale.projectCode, kProjectCode, sizeof(kProjectCode));
    std::memcpy(stale.deviceKey, kDeviceKey, sizeof(kDeviceKey));
    std::memcpy(stale.accessToken, kAccessToken, sizeof(kAccessToken));
    std::memcpy(stale.projectKey, kProjectKey, sizeof(kProjectKey));
    CHECK(ThingsLinkStorage::save(storage, stale) == Error::Ok);

    ThingsLinkMQTT client = ThingsLinkMQTT::withProjectCertificate(
        kMqttHost, kApiHttps, kProjectKey, kDeviceKey);
    client.setTransport(&mqtt);
    client.setHttpTransport(&http);
    client.setCredentialStorage(&storage);
    client.setPlatformHooks(plat.hooks());
    client.onError([](Error, const char*, void* ctx) { ++(*static_cast<int*>(ctx)); },
                   &errorCallbacks);

    // Warm boot hits cache with zero HTTP calls, connects MQTT with stale token.
    client.loop();
    CHECK(http.requests.empty());
    CHECK(mqtt.connectCalls == 1);
    CHECK(mqtt.lastUsername == kAccessToken);

    // EMQX rejects stale token (+ stray Disconnected right after must NOT clobber ProvisioningCredentials).
    mqtt.pushEvent(TransportEventType::AuthRejected);
    mqtt.pushEvent(TransportEventType::Disconnected);
    plat.nowMs += 20;
    client.loop();
    CHECK(client.state() == ConnectionState::ProvisioningCredentials);
    CHECK(errorCallbacks == 0);
    CHECK(!storage.hasData);  // Stale cache cleared!

    // Next loop() fetches fresh token kAccessToken2 once and reaches Ready!
    http.pushReply(
        200,
        std::string("{\"result\":1,\"message\":\"Device found\",\"device\":{\"access_token\":\"") +
            kAccessToken2 + "\",\"protocol_device_key\":\"" + kDeviceKey + "\"}}");
    plat.nowMs += 20;
    client.loop();
    CHECK(http.requests.size() == 1);
    CHECK(mqtt.connectCalls == 2);
    CHECK(mqtt.lastUsername == kAccessToken2);
    CHECK(storage.hasData);  // Fresh token re-cached!
    finishMqttToReady(client, mqtt, plat, kProjectCode, kDeviceKey);
  }

  // 5d. Self-heal refreshed token ALSO gets AuthRejected -> permanent AuthRejected (no infinite loop!)
  {
    MockMqttTransport mqtt;
    MockHttpTransport http;
    MockCredentialStorage storage;
    MockPlatform plat;
    Error observedErr = Error::Ok;

    StoredCredentials stale;
    stale.authMode = StoredCredentials::kAuthModeV2;
    std::memcpy(stale.projectCode, kProjectCode, sizeof(kProjectCode));
    std::memcpy(stale.deviceKey, kDeviceKey, sizeof(kDeviceKey));
    std::memcpy(stale.accessToken, kAccessToken, sizeof(kAccessToken));
    std::memcpy(stale.projectKey, kProjectKey, sizeof(kProjectKey));
    CHECK(ThingsLinkStorage::save(storage, stale) == Error::Ok);

    ThingsLinkMQTT client = ThingsLinkMQTT::withProjectCertificate(
        kMqttHost, kApiHttps, kProjectKey, kDeviceKey);
    client.setTransport(&mqtt);
    client.setHttpTransport(&http);
    client.setCredentialStorage(&storage);
    client.setPlatformHooks(plat.hooks());
    client.onError([](Error e, const char*, void* ctx) { *static_cast<Error*>(ctx) = e; },
                   &observedErr);

    client.loop();
    CHECK(http.requests.empty());
    CHECK(mqtt.connectCalls == 1);

    // 1st AuthRejected (cached) -> one-shot refresh
    mqtt.pushEvent(TransportEventType::AuthRejected);
    client.loop();
    CHECK(client.state() == ConnectionState::ProvisioningCredentials);

    http.pushReply(
        200,
        std::string("{\"result\":1,\"message\":\"Device found\",\"device\":{\"access_token\":\"") +
            kAccessToken2 + "\",\"protocol_device_key\":\"" + kDeviceKey + "\"}}");
    client.loop();
    CHECK(http.requests.size() == 1);
    CHECK(mqtt.connectCalls == 2);

    // 2nd AuthRejected (freshly fetched, NOT restored from storage) -> permanent AuthRejected!
    mqtt.pushEvent(TransportEventType::AuthRejected);
    client.loop();
    CHECK(client.state() == ConnectionState::AuthRejected);
    CHECK(observedErr == Error::AuthRejected);

    // No further HTTP calls or MQTT reconnects even after long wait.
    for (int i = 0; i < 5; ++i) {
      plat.nowMs += 60000;
      client.loop();
    }
    CHECK(http.requests.size() == 1);
    CHECK(mqtt.connectCalls == 2);
  }

  // 5e. clearStoredCredentials() with and without storage
  {
    MockMqttTransport mqtt;
    MockCredentialStorage storage;
    MockPlatform plat;
    ThingsLinkMQTT client(&mqtt, plat.hooks());

    // Without storage -> Error::Unsupported
    CHECK(client.clearStoredCredentials() == Error::Unsupported);
    CHECK(client.getLastError() == Error::Unsupported);

    // With storage -> clears persisted credentials and confirms NotFound
    StoredCredentials creds;
    creds.authMode = StoredCredentials::kAuthModeLegacy;
    std::memcpy(creds.projectCode, kProjectCode, sizeof(kProjectCode));
    std::memcpy(creds.deviceKey, kDeviceKey, sizeof(kDeviceKey));
    std::memcpy(creds.accessToken, kAccessToken, sizeof(kAccessToken));
    CHECK(ThingsLinkStorage::save(storage, creds) == Error::Ok);
    CHECK(storage.hasData);

    client.setCredentialStorage(&storage);
    CHECK(client.clearStoredCredentials() == Error::Ok);
    CHECK(!storage.hasData);
    StoredCredentials probe;
    CHECK(ThingsLinkStorage::load(storage, probe) == StorageReadStatus::NotFound);
  }
}

}  // namespace

int main() {
  testStorageBlobAndReadBackVerification();
  testUrlRequestsAndStrictResponseParsers();
  testProjectCertificateProvisioningFlow();
  testProductSecretProvisioningAndWarmBoot();
  testDevPlaintextHttpAndCachedCertSelfHealing();

  std::printf("[SUITE] test_storage_and_cert: passed=%d failed=%d\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
