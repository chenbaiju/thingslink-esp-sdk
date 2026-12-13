#include "ThingsLink.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace thingslink::esp;

int gPassed = 0;
int gFailed = 0;

void checkImpl(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::printf("[FAIL] line %d: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

constexpr char kMqttHost[] = "mqtt.example.thingslink.io";
constexpr char kApiHttps[] = "https://api.example.thingslink.io";
constexpr char kProjectCode[] = "demo_proj";
constexpr char kDeviceKey[] = "esp8266_stream_01";
constexpr char kAccessToken[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr char kProjectKey[] =
    "tlp1.demo_proj.AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
constexpr char kProductKey[] = "prod_8266";
constexpr char kProductSecret[] = "Esp8266ProductSecretForStreamTesting1234567890";

// --- Deterministic Mock IByteStream ---

class MockByteStream final : public IByteStream {
 public:
  bool connected{false};
  Error connectResult{Error::Ok};
  bool failWrite{false};
  bool eofWhenEmpty{false};
  std::size_t maxReadChunk{0};  // 0 = unlimited; 1 = extreme 1-byte TCP fragmentation
  std::uint64_t nowMs{1000ULL};
  std::uint64_t advanceOnEmptyReadMs{0ULL};

  int connectCalls{0};
  int closeCalls{0};
  std::string lastHost;
  std::uint16_t lastPort{0};
  bool lastUseTls{false};

  std::vector<std::uint8_t> txBytes;
  std::deque<std::uint8_t> rxBytes;

  void pushRx(const std::uint8_t* data, std::size_t len) {
    for (std::size_t i = 0; i < len; ++i) {
      rxBytes.push_back(data[i]);
    }
  }

  void pushRxStr(std::string_view sv) {
    pushRx(reinterpret_cast<const std::uint8_t*>(sv.data()), sv.size());
  }

  Error connect(const char* host,
                std::uint16_t port,
                bool useTls,
                const char*,
                bool,
                std::uint32_t) noexcept override {
    ++connectCalls;
    lastHost = (host != nullptr) ? host : "";
    lastPort = port;
    lastUseTls = useTls;
    if (connectResult != Error::Ok) {
      connected = false;
      return connectResult;
    }
    connected = true;
    return Error::Ok;
  }

  void close() noexcept override {
    ++closeCalls;
    connected = false;
  }

  bool isConnected() const noexcept override { return connected; }

  bool writeAll(const std::uint8_t* data, std::size_t len) noexcept override {
    if (!connected || failWrite) {
      return false;
    }
    txBytes.insert(txBytes.end(), data, data + len);
    return true;
  }

  std::ptrdiff_t readAvailable(std::uint8_t* outBuf, std::size_t maxLen) noexcept override {
    if (!connected) {
      return -1;
    }
    if (rxBytes.empty()) {
      if (eofWhenEmpty) {
        return -1;
      }
      nowMs += advanceOnEmptyReadMs;
      return 0;
    }
    std::size_t limit = maxLen;
    if (maxReadChunk > 0 && limit > maxReadChunk) {
      limit = maxReadChunk;
    }
    if (limit > rxBytes.size()) {
      limit = rxBytes.size();
    }
    for (std::size_t i = 0; i < limit; ++i) {
      outBuf[i] = rxBytes.front();
      rxBytes.pop_front();
    }
    return static_cast<std::ptrdiff_t>(limit);
  }

  std::uint64_t monotonicMs() noexcept override { return nowMs; }
};

// --- MQTT Wire Frame Helpers ---

std::vector<std::uint8_t> buildPublishPacket(std::string_view topic,
                                             std::string_view payload,
                                             std::uint8_t qos,
                                             std::uint16_t packetId = 0) {
  std::vector<std::uint8_t> body;
  body.push_back(static_cast<std::uint8_t>((topic.size() >> 8) & 0xFFU));
  body.push_back(static_cast<std::uint8_t>(topic.size() & 0xFFU));
  body.insert(body.end(), topic.begin(), topic.end());
  if (qos == 1U) {
    body.push_back(static_cast<std::uint8_t>((packetId >> 8) & 0xFFU));
    body.push_back(static_cast<std::uint8_t>(packetId & 0xFFU));
  }
  body.insert(body.end(), payload.begin(), payload.end());

  std::vector<std::uint8_t> pkt;
  pkt.push_back(static_cast<std::uint8_t>(0x30U | ((qos & 0x03U) << 1)));
  std::size_t rem = body.size();
  do {
    std::uint8_t digit = static_cast<std::uint8_t>(rem & 0x7FU);
    rem >>= 7;
    if (rem > 0U) {
      digit |= 0x80U;
    }
    pkt.push_back(digit);
  } while (rem > 0U);
  pkt.insert(pkt.end(), body.begin(), body.end());
  return pkt;
}

struct DecodedTxPacket {
  std::uint8_t type{0};
  std::uint8_t flags{0};
  std::vector<std::uint8_t> body;
};

std::vector<DecodedTxPacket> decodeTxPackets(const std::vector<std::uint8_t>& raw) {
  std::vector<DecodedTxPacket> out;
  std::size_t pos = 0;
  while (pos < raw.size()) {
    DecodedTxPacket pkt{};
    pkt.type = static_cast<std::uint8_t>((raw[pos] >> 4) & 0x0FU);
    pkt.flags = static_cast<std::uint8_t>(raw[pos] & 0x0FU);
    ++pos;
    std::size_t remLen = 0;
    std::size_t shift = 0;
    while (pos < raw.size()) {
      const std::uint8_t b = raw[pos++];
      remLen |= static_cast<std::size_t>(b & 0x7FU) << shift;
      shift += 7;
      if ((b & 0x80U) == 0U) {
        break;
      }
    }
    if (pos + remLen > raw.size()) {
      break;
    }
    pkt.body.assign(raw.begin() + static_cast<std::ptrdiff_t>(pos),
                    raw.begin() + static_cast<std::ptrdiff_t>(pos + remLen));
    pos += remLen;
    out.push_back(pkt);
  }
  return out;
}

struct RecordedEvent {
  TransportEventType type{TransportEventType::Disconnected};
  int packetId{0};
  std::uint8_t grantedQos{0};
  int nativeCode{0};
  std::string topic;
  std::string payload;
};

void recordEventCb(const TransportEvent& ev, void* ctx) {
  auto* list = static_cast<std::vector<RecordedEvent>*>(ctx);
  RecordedEvent r{};
  r.type = ev.type;
  r.packetId = ev.packetId;
  r.grantedQos = ev.grantedQos;
  r.nativeCode = ev.nativeCode;
  r.topic.assign(ev.topic.data(), ev.topic.size());
  if (ev.payload != nullptr && ev.payloadLen > 0U) {
    r.payload.assign(reinterpret_cast<const char*>(ev.payload), ev.payloadLen);
  }
  list->push_back(r);
}

MqttConnectConfig defaultMqttCfg() {
  MqttConnectConfig cfg{};
  cfg.host = kMqttHost;
  cfg.port = 8883;
  cfg.clientId = "tl-esp-demo_proj-esp8266_stream_01";
  cfg.username = kAccessToken;
  cfg.password = kProjectKey;
  cfg.useTls = true;
  cfg.keepAliveSec = 30;
  cfg.networkTimeoutMs = 5000;
  cfg.cleanSession = true;
  return cfg;
}

// --- Test 1: BearSSL X.509 Error Classifier ---

void testBearSslErrorClassifier() {
  CHECK(!isBearSslCertVerifyError(0));
  CHECK(!isBearSslCertVerifyError(-1));
  CHECK(!isBearSslCertVerifyError(1));
  CHECK(!isBearSslCertVerifyError(31));
  CHECK(!isBearSslCertVerifyError(32));  // BR_ERR_X509_OK is NOT an error
  CHECK(isBearSslCertVerifyError(33));
  CHECK(isBearSslCertVerifyError(42));
  CHECK(isBearSslCertVerifyError(54));
  CHECK(isBearSslCertVerifyError(63));
  CHECK(!isBearSslCertVerifyError(64));
  CHECK(!isBearSslCertVerifyError(256));
}

// --- Test 2: StreamMqttTransport Protocol & Negative Cases ---

void testStreamMqttProtocolAndNegatives() {
  // 2a. TLS error from underlying stream propagates as Error::TlsFailed
  {
    MockByteStream stream;
    stream.connectResult = Error::TlsFailed;
    StreamMqttTransport tr(&stream);
    CHECK(tr.connect(defaultMqttCfg()) == Error::TlsFailed);
    CHECK(!tr.isConnected());
  }

  // 2b. CONNECT encoding + CONNACK OK + fragmented 1-byte QoS 1 PUBLISH auto-PUBACK + SUBACK + Keep-Alive
  {
    MockByteStream stream;
    stream.maxReadChunk = 1;  // Extreme 1-byte TCP fragmentation!
    StreamMqttTransport tr(&stream);
    std::vector<RecordedEvent> events;

    CHECK(tr.connect(defaultMqttCfg()) == Error::Ok);
    CHECK(!tr.isConnected());

    const auto connectPkts = decodeTxPackets(stream.txBytes);
    CHECK(connectPkts.size() == 1);
    CHECK(connectPkts[0].type == 1U);  // CONNECT
    CHECK(connectPkts[0].body.size() >= 10);
    CHECK(connectPkts[0].body[2] == 'M' && connectPkts[0].body[3] == 'Q' &&
          connectPkts[0].body[4] == 'T' && connectPkts[0].body[5] == 'T');
    CHECK(connectPkts[0].body[6] == 0x04U);  // MQTT 3.1.1
    CHECK(connectPkts[0].body[7] == 0xC2U);  // User + Pass + CleanSession

    // Push CONNACK(sessionPresent=0, rc=0)
    const std::uint8_t connackOk[4] = {0x20U, 0x02U, 0x00U, 0x00U};
    stream.pushRx(connackOk, sizeof(connackOk));
    tr.poll(recordEventCb, &events);
    CHECK(tr.isConnected());
    CHECK(events.size() == 1 && events[0].type == TransportEventType::Connected);

    // SUBSCRIBE QoS 1 + SUBACK (QoS 1, 0x80, QoS 0)
    stream.txBytes.clear();
    int subPid1 = 0;
    CHECK(tr.subscribe("tc/v1/demo_proj/esp8266_stream_01/down/property/set", 1U, &subPid1) == Error::Ok);
    CHECK(subPid1 == 1);
    const auto subPkts = decodeTxPackets(stream.txBytes);
    CHECK(subPkts.size() == 1 && subPkts[0].type == 8U && subPkts[0].flags == 0x02U);

    const std::uint8_t subackOk[5] = {0x90U, 0x03U, 0x00U, 0x01U, 0x01U};
    const std::uint8_t subackDeny[5] = {0x90U, 0x03U, 0x00U, 0x02U, 0x80U};
    const std::uint8_t subackQos0[5] = {0x90U, 0x03U, 0x00U, 0x03U, 0x00U};
    stream.pushRx(subackOk, sizeof(subackOk));
    stream.pushRx(subackDeny, sizeof(subackDeny));
    stream.pushRx(subackQos0, sizeof(subackQos0));
    events.clear();
    tr.poll(recordEventCb, &events);
    CHECK(events.size() == 3);
    CHECK(events[0].type == TransportEventType::Subscribed && events[0].packetId == 1 &&
          events[0].grantedQos == 1U);
    CHECK(events[1].type == TransportEventType::Subscribed && events[1].packetId == 2 &&
          events[1].grantedQos == 0x80U);
    CHECK(events[2].type == TransportEventType::Subscribed && events[2].packetId == 3 &&
          events[2].grantedQos == 0U);

    // Outbound PUBLISH QoS 1 + QoS 0 + inbound PUBACK
    stream.txBytes.clear();
    int pubPid = 0;
    const char* msg = "{\"t\":22}";
    CHECK(tr.publish("tc/v1/demo_proj/esp8266_stream_01/up/property/report",
                     reinterpret_cast<const std::uint8_t*>(msg), std::strlen(msg), 1U, false,
                     &pubPid) == Error::Ok);
    CHECK(pubPid == 2);
    CHECK(tr.publish("tc/v1/demo_proj/esp8266_stream_01/up/data/ch0",
                     reinterpret_cast<const std::uint8_t*>("bin"), 3U, 0U, false, nullptr) == Error::Ok);
    const auto pubTx = decodeTxPackets(stream.txBytes);
    CHECK(pubTx.size() == 2);
    CHECK(pubTx[0].type == 3U && pubTx[0].flags == 0x02U);  // QoS 1, retained=0
    CHECK(pubTx[1].type == 3U && pubTx[1].flags == 0x00U);  // QoS 0, retained=0

    const std::uint8_t pubackRx[4] = {0x40U, 0x02U, 0x00U, 0x02U};
    stream.pushRx(pubackRx, sizeof(pubackRx));
    events.clear();
    tr.poll(recordEventCb, &events);
    CHECK(events.size() == 1 && events[0].type == TransportEventType::Published &&
          events[0].packetId == 2);

    // Inbound QoS 1 PUBLISH (1-byte fragmented!) -> MUST auto-send 4-byte PUBACK + deliver Message
    stream.txBytes.clear();
    const auto inQos1 = buildPublishPacket("tc/v1/demo_proj/esp8266_stream_01/down/data/ch1",
                                           "hello-qos1", 1U, 0x1234U);
    stream.pushRx(inQos1.data(), inQos1.size());
    events.clear();
    tr.poll(recordEventCb, &events);
    CHECK(events.size() == 1 && events[0].type == TransportEventType::Message);
    CHECK(events[0].topic == "tc/v1/demo_proj/esp8266_stream_01/down/data/ch1");
    CHECK(events[0].payload == "hello-qos1");
    CHECK(events[0].packetId == 0x1234);
    CHECK(stream.txBytes.size() == 4);
    CHECK(stream.txBytes[0] == 0x40U && stream.txBytes[1] == 0x02U &&
          stream.txBytes[2] == 0x12U && stream.txBytes[3] == 0x34U);

    // Inbound QoS 0 PUBLISH -> delivers Message with ZERO PUBACK written
    stream.txBytes.clear();
    const auto inQos0 = buildPublishPacket("tc/v1/demo_proj/esp8266_stream_01/down/data/ch0",
                                           "hello-qos0", 0U);
    stream.pushRx(inQos0.data(), inQos0.size());
    events.clear();
    tr.poll(recordEventCb, &events);
    CHECK(events.size() == 1 && events[0].type == TransportEventType::Message);
    CHECK(events[0].payload == "hello-qos0");
    CHECK(stream.txBytes.empty());

    // Keep-Alive: advance 30s -> sends PINGREQ (0xC0, 0x00) -> PINGRESP clears wait -> next timeout disconnects!
    stream.txBytes.clear();
    stream.nowMs += 30000ULL;
    events.clear();
    tr.poll(recordEventCb, &events);
    CHECK(stream.txBytes.size() == 2 && stream.txBytes[0] == 0xC0U && stream.txBytes[1] == 0x00U);
    CHECK(tr.isConnected());

    const std::uint8_t pingresp[2] = {0xD0U, 0x00U};
    stream.pushRx(pingresp, sizeof(pingresp));
    stream.nowMs += 1000ULL;
    tr.poll(recordEventCb, &events);
    CHECK(tr.isConnected());

    // Next PINGREQ with NO PINGRESP -> after 5000ms timeout -> fail-closed Disconnected!
    stream.txBytes.clear();
    stream.nowMs += 30000ULL;
    tr.poll(recordEventCb, &events);
    CHECK(stream.txBytes.size() == 2 && stream.txBytes[0] == 0xC0U);
    stream.nowMs += 5000ULL;
    events.clear();
    tr.poll(recordEventCb, &events);
    CHECK(!tr.isConnected());
    CHECK(!stream.isConnected());
    CHECK(events.size() == 1 && events[0].type == TransportEventType::Disconnected);
  }

  // 2c. CONNACK BAD_USERNAME (4), NOT_AUTHORIZED (5), sessionPresent != 0, CONNACK timeout, malformed RL
  {
    for (std::uint8_t rc : {std::uint8_t(4U), std::uint8_t(5U)}) {
      MockByteStream stream;
      StreamMqttTransport tr(&stream);
      std::vector<RecordedEvent> events;
      CHECK(tr.connect(defaultMqttCfg()) == Error::Ok);
      const std::uint8_t connack[4] = {0x20U, 0x02U, 0x00U, rc};
      stream.pushRx(connack, sizeof(connack));
      tr.poll(recordEventCb, &events);
      CHECK(!tr.isConnected());
      CHECK(!stream.isConnected());
      CHECK(events.size() == 1 && events[0].type == TransportEventType::AuthRejected &&
            events[0].nativeCode == static_cast<int>(rc));
    }

    // sessionPresent != 0 when cleanSession = true -> fail-closed Disconnected
    {
      MockByteStream stream;
      StreamMqttTransport tr(&stream);
      std::vector<RecordedEvent> events;
      CHECK(tr.connect(defaultMqttCfg()) == Error::Ok);
      const std::uint8_t connackBadSp[4] = {0x20U, 0x02U, 0x01U, 0x00U};
      stream.pushRx(connackBadSp, sizeof(connackBadSp));
      tr.poll(recordEventCb, &events);
      CHECK(!tr.isConnected());
      CHECK(events.size() == 1 && events[0].type == TransportEventType::Disconnected);
    }

    // CONNACK timeout -> fail-closed Disconnected
    {
      MockByteStream stream;
      StreamMqttTransport tr(&stream);
      std::vector<RecordedEvent> events;
      CHECK(tr.connect(defaultMqttCfg()) == Error::Ok);
      stream.nowMs += 5000ULL;
      tr.poll(recordEventCb, &events);
      CHECK(!tr.isConnected());
      CHECK(events.size() == 1 && events[0].type == TransportEventType::Disconnected);
    }

    // Malformed 5-byte remaining length -> fail-closed Disconnected
    {
      MockByteStream stream;
      StreamMqttTransport tr(&stream);
      std::vector<RecordedEvent> events;
      CHECK(tr.connect(defaultMqttCfg()) == Error::Ok);
      const std::uint8_t connackOk[4] = {0x20U, 0x02U, 0x00U, 0x00U};
      stream.pushRx(connackOk, sizeof(connackOk));
      tr.poll(recordEventCb, &events);
      CHECK(tr.isConnected());

      const std::uint8_t badRl[6] = {0x30U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x01U};
      stream.pushRx(badRl, sizeof(badRl));
      events.clear();
      tr.poll(recordEventCb, &events);
      CHECK(!tr.isConnected());
      CHECK(events.size() == 1 && events[0].type == TransportEventType::Disconnected);
    }
  }
}

// --- Test 3: Full ThingsLinkMQTT End-to-End Over StreamMqttTransport + MockByteStream ---

void testFullThingsLinkMqttOverStreamTransport() {
  MockByteStream stream;
  stream.maxReadChunk = 7;  // Arbitrarily fragmented TCP stream
  StreamMqttTransport transport(&stream);

  struct HookState {
    MockByteStream* s{nullptr};
    std::uint8_t rng{0x11};
  } hookState{&stream, 0x11};

  PlatformHooks hooks{};
  hooks.monotonicMs = [](void* ctx) noexcept -> std::uint64_t {
    return static_cast<HookState*>(ctx)->s->nowMs;
  };
  hooks.fillRandom = [](std::uint8_t* buf, std::size_t len, void* ctx) noexcept -> bool {
    auto* st = static_cast<HookState*>(ctx);
    for (std::size_t i = 0; i < len; ++i) {
      buf[i] = st->rng++;
    }
    return true;
  };
  hooks.wifiIsConnected = [](void*) noexcept -> bool { return true; };
  hooks.ctx = &hookState;

  ThingsLinkMQTT client(&transport, hooks);
  CHECK(client.configureV2Credentials(kMqttHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

  int cmdCalls = 0;
  struct CmdCtx {
    ThingsLinkMQTT* client;
    int* calls;
  } cmdCtx{&client, &cmdCalls};
  client.onCommand(
      [](const CommandEvent& ev, void* ctx) {
        auto* c = static_cast<CmdCtx*>(ctx);
        ++(*c->calls);
        (void)c->client->replyCommand(ev.commandId, ReplyStatus::Success, "{\"ok\":true}");
      },
      &cmdCtx);

  // 1. Connect -> send CONNECT
  client.loop();
  CHECK(stream.connectCalls == 1);
  CHECK(decodeTxPackets(stream.txBytes).size() == 1);
  stream.txBytes.clear();

  // 2. Broker sends CONNACK -> client subscribes 4 core topics
  const std::uint8_t connackOk[4] = {0x20U, 0x02U, 0x00U, 0x00U};
  stream.pushRx(connackOk, sizeof(connackOk));
  client.loop();
  const auto subPkts = decodeTxPackets(stream.txBytes);
  CHECK(subPkts.size() == 4);
  stream.txBytes.clear();

  // 3. Broker sends 4 SUBACKs (QoS 1) -> client sends up/time/request
  for (const auto& sp : subPkts) {
    CHECK(sp.type == 8U && sp.body.size() >= 2);
    const std::uint8_t suback[5] = {0x90U, 0x03U, sp.body[0], sp.body[1], 0x01U};
    stream.pushRx(suback, sizeof(suback));
  }
  client.loop();
  const auto timeReqPkts = decodeTxPackets(stream.txBytes);
  CHECK(timeReqPkts.size() == 1 && timeReqPkts[0].type == 3U);
  // Extract topic + payload from QoS 1 PUBLISH body
  const std::size_t trTopicLen = (static_cast<std::size_t>(timeReqPkts[0].body[0]) << 8) |
                                 static_cast<std::size_t>(timeReqPkts[0].body[1]);
  const std::string trPayload(
      reinterpret_cast<const char*>(timeReqPkts[0].body.data() + 2 + trTopicLen + 2),
      timeReqPkts[0].body.size() - 2 - trTopicLen - 2);
  const std::size_t ridPos = trPayload.find("\"requestId\":\"");
  CHECK(ridPos != std::string::npos);
  const std::string nonce = trPayload.substr(ridPos + 13, 32);
  stream.txBytes.clear();

  // 4. Broker replies on down/time/reply (QoS 1) -> client becomes Ready & auto-PUBACKs!
  stream.nowMs += 30ULL;
  const auto timeReplyPkt = buildPublishPacket(
      std::string("tc/v1/") + kProjectCode + "/" + kDeviceKey + "/down/time/reply",
      std::string("{\"requestId\":\"") + nonce +
          "\",\"serverTimeMs\":1775000000000,\"resolutionMs\":1}",
      1U, 0x0021U);
  stream.pushRx(timeReplyPkt.data(), timeReplyPkt.size());
  client.loop();
  CHECK(client.isReady());
  const auto afterSyncTx = decodeTxPackets(stream.txBytes);
  CHECK(afterSyncTx.size() == 1 && afterSyncTx[0].type == 4U &&
        afterSyncTx[0].body[0] == 0x00U && afterSyncTx[0].body[1] == 0x21U);  // PUBACK!
  stream.txBytes.clear();

  // 5. reportProperty sends valid QoS 1 PUBLISH on wire
  CHECK(client.reportProperty("{\"temp\":25.5}") == Error::Ok);
  const auto propTx = decodeTxPackets(stream.txBytes);
  CHECK(propTx.size() == 1 && propTx[0].type == 3U && propTx[0].flags == 0x02U);
  stream.txBytes.clear();

  // 6. Inbound command QoS 1 -> callback once + reply sent; duplicate QoS 1 -> callback NOT re-run, reply replayed!
  const char* cmdUuid = "01993c89-7b21-7a31-8f90-aabbccddeeff";
  const std::string cmdTopic =
      std::string("tc/v1/") + kProjectCode + "/" + kDeviceKey + "/down/command/" + cmdUuid;
  const std::string cmdBody =
      std::string("{\"targetDeviceKey\":\"") + kDeviceKey +
      "\",\"commandKey\":\"ping\",\"input\":{},\"attempt\":1}";

  const auto cmdPkt1 = buildPublishPacket(cmdTopic, cmdBody, 1U, 0x0041U);
  stream.pushRx(cmdPkt1.data(), cmdPkt1.size());
  client.loop();
  CHECK(cmdCalls == 1);
  const auto cmdTx1 = decodeTxPackets(stream.txBytes);
  CHECK(cmdTx1.size() == 2);  // PUBACK + reply PUBLISH
  CHECK(cmdTx1[0].type == 4U && cmdTx1[1].type == 3U);
  const std::vector<std::uint8_t> firstReplyBody(
      cmdTx1[1].body.begin() + 2 +
          static_cast<std::ptrdiff_t>((static_cast<std::size_t>(cmdTx1[1].body[0]) << 8) |
                                      cmdTx1[1].body[1]) +
          2,
      cmdTx1[1].body.end());
  stream.txBytes.clear();

  // Duplicate QoS 1 redelivery with different MQTT packetId -> idempotent replay of exact original bytes!
  const auto cmdPkt2 = buildPublishPacket(cmdTopic, cmdBody, 1U, 0x0042U);
  stream.pushRx(cmdPkt2.data(), cmdPkt2.size());
  client.loop();
  CHECK(cmdCalls == 1);  // Callback NOT executed twice!
  const auto cmdTx2 = decodeTxPackets(stream.txBytes);
  CHECK(cmdTx2.size() == 2 && cmdTx2[0].type == 4U && cmdTx2[1].type == 3U);
  const std::vector<std::uint8_t> replayReplyBody(
      cmdTx2[1].body.begin() + 2 +
          static_cast<std::ptrdiff_t>((static_cast<std::size_t>(cmdTx2[1].body[0]) << 8) |
                                      cmdTx2[1].body[1]) +
          2,
      cmdTx2[1].body.end());
  CHECK(firstReplyBody == replayReplyBody);
}

// --- Test 4: StreamHttpTransport + ThingsLinkCertClient ---

void testStreamHttpTransportAndCertClient() {
  // 4a. HTTP 200 Content-Length + Project-Key header -> fetchProjectCertificate succeeds & closes stream
  {
    MockByteStream stream;
    StreamHttpTransport http(&stream);
    ThingsLinkCertClient certClient(&http);

    const std::string jsonBody =
        std::string("{\"result\":1,\"message\":\"ok\",\"device\":{\"access_token\":\"") +
        kAccessToken + "\",\"protocol_device_key\":\"esp8266_auth_key\"}}";
    const std::string rawHttp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: " + std::to_string(jsonBody.size()) + "\r\n"
        "Connection: close\r\n\r\n" +
        jsonBody;
    stream.pushRxStr(rawHttp);

    CertificateResult res{};
    CHECK(certClient.fetchProjectCertificate(kApiHttps, kProjectKey, kDeviceKey, "", "", res) ==
          Error::Ok);
    CHECK(std::string_view(res.accessToken) == kAccessToken);
    CHECK(std::string_view(res.protocolDeviceKey) == "esp8266_auth_key");
    CHECK(stream.closeCalls >= 1 && !stream.isConnected());

    const std::string reqText(reinterpret_cast<const char*>(stream.txBytes.data()),
                              stream.txBytes.size());
    CHECK(reqText.find("POST /device/v1/certificate HTTP/1.1\r\n") == 0);
    CHECK(reqText.find(std::string("Project-Key: ") + kProjectKey + "\r\n") != std::string::npos);
    CHECK(reqText.find("Connection: close\r\n") != std::string::npos);
  }

  // 4b. HTTP 201 Transfer-Encoding: chunked (1-byte fragmented + chunk ext + trailer!) -> register succeeds
  {
    MockByteStream stream;
    stream.maxReadChunk = 1;
    StreamHttpTransport http(&stream);
    ThingsLinkCertClient certClient(&http);

    const std::string p1 = std::string("{\"deviceKey\":\"") + kDeviceKey + "\",";
    const std::string p2 = std::string("\"accessToken\":\"") + kAccessToken + "\"}";
    char c1Hex[16]{};
    char c2Hex[16]{};
    std::snprintf(c1Hex, sizeof(c1Hex), "%zx", p1.size());
    std::snprintf(c2Hex, sizeof(c2Hex), "%zx", p2.size());

    const std::string rawHttp =
        "HTTP/1.1 201 Created\r\n"
        "Transfer-Encoding: CHUNKED\r\n"
        "Content-Type: application/json\r\n\r\n" +
        std::string(c1Hex) + ";ext=1\r\n" + p1 + "\r\n" +
        std::string(c2Hex) + "\r\n" + p2 + "\r\n"
        "0\r\nX-Trailer: ok\r\n\r\n";
    stream.pushRxStr(rawHttp);

    RegistrationResult res{};
    CHECK(certClient.registerWithProductSecret(kApiHttps, kProjectCode, kProductKey,
                                               kProductSecret, kDeviceKey, res) == Error::Ok);
    CHECK(std::string_view(res.deviceKey) == kDeviceKey);
    CHECK(std::string_view(res.accessToken) == kAccessToken);
    CHECK(stream.closeCalls >= 1 && !stream.isConnected());
  }

  // 4c. Oversized Content-Length and oversized chunked body -> TooLarge + truncated + closed
  {
    MockByteStream stream;
    StreamHttpTransport http(&stream);
    HttpPostRequest req{};
    std::snprintf(req.url, sizeof(req.url), "%s/device/v1/certificate", kApiHttps);
    std::snprintf(req.body, sizeof(req.body), "{}");
    req.bodyLen = 2;

    stream.pushRxStr("HTTP/1.1 200 OK\r\nContent-Length: 99999\r\n\r\n{}");
    HttpPostResponse resp{};
    CHECK(http.postJson(req, resp) == Error::TooLarge);
    CHECK(resp.truncated);
    CHECK(stream.closeCalls == 1 && !stream.isConnected());

    // Oversized chunked body
    stream.rxBytes.clear();
    stream.pushRxStr("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2000\r\n");
    CHECK(http.postJson(req, resp) == Error::TooLarge);
    CHECK(resp.truncated);
    CHECK(stream.closeCalls == 2 && !stream.isConnected());
  }

  // 4d. Premature TCP EOF mid-body -> TransportFailed + cleared body + closed
  {
    MockByteStream stream;
    stream.eofWhenEmpty = true;
    StreamHttpTransport http(&stream);
    HttpPostRequest req{};
    std::snprintf(req.url, sizeof(req.url), "%s/device/v1/certificate", kApiHttps);
    std::snprintf(req.body, sizeof(req.body), "{}");
    req.bodyLen = 2;

    stream.pushRxStr("HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\n{\"partial\":");
    HttpPostResponse resp{};
    CHECK(http.postJson(req, resp) == Error::TransportFailed);
    CHECK(resp.bodyLen == 0U);
    CHECK(stream.closeCalls == 1 && !stream.isConnected());
  }

  // 4e. HTTP 302 redirect NEVER followed (connectCalls == 1, no secret leaked to redirect target!)
  {
    MockByteStream stream;
    StreamHttpTransport http(&stream);
    ThingsLinkCertClient certClient(&http);

    stream.pushRxStr(
        "HTTP/1.1 302 Found\r\n"
        "Location: https://evil.example/steal\r\n"
        "Content-Length: 0\r\n\r\n");
    CertificateResult res{};
    CHECK(certClient.fetchProjectCertificate(kApiHttps, kProjectKey, kDeviceKey, "", "", res) !=
          Error::Ok);
    CHECK(stream.connectCalls == 1);
    CHECK(stream.closeCalls >= 1 && !stream.isConnected());
  }

  // 4f. TLS failure from stream propagates as Error::TlsFailed and closes stream
  {
    MockByteStream stream;
    stream.connectResult = Error::TlsFailed;
    StreamHttpTransport http(&stream);
    ThingsLinkCertClient certClient(&http);

    CertificateResult res{};
    CHECK(certClient.fetchProjectCertificate(kApiHttps, kProjectKey, kDeviceKey, "", "", res) ==
          Error::TlsFailed);
    CHECK(stream.closeCalls >= 1 && !stream.isConnected());
  }
}

// --- Test 5: HTTP Request URL & Strict MQTT packetId/SUBACK Regressions ---

void testHttpUrlAndStrictMqttRegressions() {
  // 5a. Fix 1: 240-byte apiBaseUrl + /api/v1/emqx/register-by-product-identifier (total 283 B > 256 B)
  {
    const std::string origin = "https://api.example.thingslink.io";
    const std::string basePath = std::string("/") + std::string(240 - origin.size() - 1, 'p');
    const std::string baseUrl240 = origin + basePath;
    CHECK(baseUrl240.size() == 240U);

    HttpPostRequest req{};
    CHECK(buildProductIdentifierRegisterRequest(
              baseUrl240, kProjectCode, "acme.sensor.v1", kProductSecret, kDeviceKey, false, req) ==
          Error::Ok);
    const std::string_view fullUrl(req.url);
    CHECK(fullUrl.size() == 283U);  // 240 + 43 = 283 > 256 && <= 320

    MockByteStream stream;
    StreamHttpTransport http(&stream);
    const std::string respBody =
        std::string("{\"deviceKey\":\"") + kDeviceKey + "\",\"accessToken\":\"" + kAccessToken + "\"}";
    stream.pushRxStr(
        "HTTP/1.1 201 Created\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(respBody.size()) + "\r\nConnection: close\r\n\r\n" + respBody);

    HttpPostResponse resp{};
    CHECK(http.postJson(req, resp) == Error::Ok);
    CHECK(resp.statusCode == 201);
    CHECK(stream.closeCalls >= 1 && !stream.isConnected());

    const std::string sentReq(reinterpret_cast<const char*>(stream.txBytes.data()),
                              stream.txBytes.size());
    const std::string expectedRequestLine =
        "POST " + basePath + "/api/v1/emqx/register-by-product-identifier HTTP/1.1\r\n";
    CHECK(sentReq.find(expectedRequestLine) == 0U);

    RegistrationResult reg{};
    CHECK(parseRegistrationResponse(resp.statusCode, std::string_view(resp.body, resp.bodyLen),
                                    resp.truncated, reg) == Error::Ok);
    CHECK(std::string_view(reg.deviceKey) == kDeviceKey);
    CHECK(std::string_view(reg.accessToken) == kAccessToken);

    // Public parseApiBaseUrl() MUST still strictly reject > 256-byte base URLs
    const std::string baseUrl257 = origin + "/" + std::string(257 - origin.size() - 1, 'q');
    CHECK(baseUrl257.size() == 257U);
    ParsedHttpEndpoint ep{};
    CHECK(parseApiBaseUrl(baseUrl257, false, ep) == Error::InvalidArgument);
  }

  // Helper to get a connected StreamMqttTransport
  auto connectStreamMqtt = [](MockByteStream& stream, StreamMqttTransport& tr) {
    std::vector<RecordedEvent> evs;
    CHECK(tr.connect(defaultMqttCfg()) == Error::Ok);
    const std::uint8_t connackOk[4] = {0x20U, 0x02U, 0x00U, 0x00U};
    stream.pushRx(connackOk, sizeof(connackOk));
    tr.poll(recordEventCb, &evs);
    CHECK(tr.isConnected());
    stream.txBytes.clear();
  };

  // 5b. Fix 3: Inbound QoS 1 PUBLISH with packetId == 0 -> fail-closed Disconnected, ZERO PUBACK bytes!
  {
    MockByteStream stream;
    StreamMqttTransport tr(&stream);
    connectStreamMqtt(stream, tr);

    const auto badPub = buildPublishPacket("tc/v1/demo_proj/esp8266_stream_01/down/data/ch1",
                                           "payload", 1U, 0x0000U);
    stream.pushRx(badPub.data(), badPub.size());
    std::vector<RecordedEvent> events;
    tr.poll(recordEventCb, &events);
    CHECK(!tr.isConnected());
    CHECK(!stream.isConnected());
    CHECK(stream.txBytes.empty());  // No PUBACK sent for invalid packetId == 0!
    CHECK(events.size() == 1 && events[0].type == TransportEventType::Disconnected);
  }

  // 5c. Fix 3: Inbound PUBACK(pid=0), SUBACK(pid=0), UNSUBACK(pid=0) -> fail-closed Disconnected
  {
    const std::vector<std::vector<std::uint8_t>> badPidZeroFrames = {
        {0x40U, 0x02U, 0x00U, 0x00U},        // PUBACK pid=0
        {0x90U, 0x03U, 0x00U, 0x00U, 0x01U}, // SUBACK pid=0
        {0xB0U, 0x02U, 0x00U, 0x00U},        // UNSUBACK pid=0
    };
    for (const auto& frame : badPidZeroFrames) {
      MockByteStream stream;
      StreamMqttTransport tr(&stream);
      connectStreamMqtt(stream, tr);

      stream.pushRx(frame.data(), frame.size());
      std::vector<RecordedEvent> events;
      tr.poll(recordEventCb, &events);
      CHECK(!tr.isConnected());
      CHECK(!stream.isConnected());
      CHECK(events.size() == 1 && events[0].type == TransportEventType::Disconnected);
    }
  }

  // 5d. Fix 3: Malformed SUBACK (remLen==2 missing rc, remLen==4 extra byte, rc==0x03 invalid) -> Disconnected
  {
    const std::vector<std::vector<std::uint8_t>> badSubacks = {
        {0x90U, 0x02U, 0x00U, 0x01U},               // remLen == 2 (missing return code)
        {0x90U, 0x04U, 0x00U, 0x01U, 0x01U, 0x01U}, // remLen == 4 (multi-byte payload)
        {0x90U, 0x03U, 0x00U, 0x01U, 0x03U},        // invalid return code 0x03
    };
    for (const auto& frame : badSubacks) {
      MockByteStream stream;
      StreamMqttTransport tr(&stream);
      connectStreamMqtt(stream, tr);

      stream.pushRx(frame.data(), frame.size());
      std::vector<RecordedEvent> events;
      tr.poll(recordEventCb, &events);
      CHECK(!tr.isConnected());
      CHECK(!stream.isConnected());
      CHECK(events.size() == 1 && events[0].type == TransportEventType::Disconnected);
    }

    // Valid SUBACK with 0x80 MUST still emit Subscribed(grantedQos=0x80)
    {
      MockByteStream stream;
      StreamMqttTransport tr(&stream);
      connectStreamMqtt(stream, tr);

      const std::uint8_t suback80[5] = {0x90U, 0x03U, 0x00U, 0x07U, 0x80U};
      stream.pushRx(suback80, sizeof(suback80));
      std::vector<RecordedEvent> events;
      tr.poll(recordEventCb, &events);
      CHECK(tr.isConnected());
      CHECK(events.size() == 1 && events[0].type == TransportEventType::Subscribed &&
            events[0].packetId == 7 && events[0].grantedQos == 0x80U);
    }
  }

  // 5e. WSS fail-closed: StreamMqttTransport MUST return Error::Unsupported without opening stream
  {
    MockByteStream stream;
    StreamMqttTransport tr(&stream);
    MqttConnectConfig wssCfg = defaultMqttCfg();
    wssCfg.port = kDefaultMqttWssPort;
    wssCfg.transportMode = TransportMode::MqttWss;
    wssCfg.websocketPath = "/mqtt";
    wssCfg.useTls = true;
    CHECK(tr.connect(wssCfg) == Error::Unsupported);
    CHECK(stream.connectCalls == 0);
    CHECK(!tr.isConnected());

    // Even with useTls=false, StreamMqttTransport still fails closed with Error::Unsupported
    wssCfg.useTls = false;
    CHECK(tr.connect(wssCfg) == Error::Unsupported);
    CHECK(stream.connectCalls == 0);
  }
}

}  // namespace

int main() {
  testBearSslErrorClassifier();
  testStreamMqttProtocolAndNegatives();
  testFullThingsLinkMqttOverStreamTransport();
  testStreamHttpTransportAndCertClient();
  testHttpUrlAndStrictMqttRegressions();

  std::printf("[SUITE] test_stream_transport: passed=%d failed=%d\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
