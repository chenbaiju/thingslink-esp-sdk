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
constexpr char kDeviceKey[] = "esp32_softap_01";
constexpr char kAccessToken[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr char kProjectKey[] =
    "tlp1.demo_proj.AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
constexpr char kProductKey[] = "prod_demo";
constexpr char kProductSecret[] = "SuperSecretProductKeyForProvisioning1234567890";
constexpr char kWifiPassSecret[] = "MySuperSecretWiFiPassword!2026";

// --- Mock Wi-Fi Storage ---

class MockWifiStorage final : public IWiFiStorage {
 public:
  bool hasData{false};
  std::vector<std::uint8_t> blob;
  bool failLoad{false};
  bool failSave{false};
  bool failClear{false};
  bool ignoreClear{false};
  bool corruptReadBackBit{false};
  int saveCalls{0};
  int loadCalls{0};
  int clearCalls{0};

  StorageReadStatus loadBlob(std::uint8_t* outBuf,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept override {
    ++loadCalls;
    outLen = 0;
    if (failLoad) {
      return StorageReadStatus::Error;
    }
    if (!hasData) {
      return StorageReadStatus::NotFound;
    }
    if (blob.size() > outCap) {
      return StorageReadStatus::Error;
    }
    std::memcpy(outBuf, blob.data(), blob.size());
    outLen = blob.size();
    return StorageReadStatus::Found;
  }

  Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept override {
    ++saveCalls;
    if (failSave) {
      return Error::StorageFailed;
    }
    blob.assign(data, data + len);
    if (corruptReadBackBit && blob.size() > 16) {
      blob[12] ^= 0x01U;
    }
    hasData = true;
    return Error::Ok;
  }

  Error clearBlob() noexcept override {
    ++clearCalls;
    if (failClear) {
      return Error::StorageFailed;
    }
    if (!ignoreClear) {
      hasData = false;
      blob.clear();
    }
    return Error::Ok;
  }
};

// --- Mock Wi-Fi Portal Platform ---

class MockWifiPortalPlatform final : public IWiFiPortalPlatform {
 public:
  std::uint64_t nowMs{10000ULL};
  std::string chipSuffix{"A1B2C3"};
  bool apActive{false};
  bool failStartAp{false};
  bool staConnected{false};
  std::string lastApSsid;
  std::string lastApPass;
  std::string lastStaSsid;
  std::string lastStaPass;
  int startApCalls{0};
  int stopApCalls{0};
  int startStaCalls{0};
  int disconnectStaCalls{0};
  std::uint16_t portalPort{80};
  std::vector<WifiScanEntry> scanResults;
  std::vector<std::string> logs;

  struct PendingReq {
    PortalHttpMethod method{PortalHttpMethod::Get};
    std::string path;
    std::string body;
    std::size_t rawBodyBytes{0};
  };
  std::deque<PendingReq> pendingReqs;
  std::vector<int> recordedStatuses;
  std::vector<std::string> recordedBodies;

  std::uint64_t monotonicMs() noexcept override { return nowMs; }

  bool getChipSuffix(char* out, std::size_t cap) noexcept override {
    if (out == nullptr || cap <= chipSuffix.size()) {
      return false;
    }
    std::memcpy(out, chipSuffix.c_str(), chipSuffix.size() + 1);
    return true;
  }

  void getDiagnostics(DeviceDiagnostics& out) noexcept override {
    out.clear();
    std::snprintf(out.chipId, sizeof(out.chipId), "AABBCCA1B2C3");
    std::snprintf(out.chipModel, sizeof(out.chipModel), "ESP32-S3");
    std::snprintf(out.sdkVersion, sizeof(out.sdkVersion), "0.1.0");
    std::snprintf(out.coreOrIdfVer, sizeof(out.coreOrIdfVer), "v5.1.4");
    out.cpuFreqMhz = 240U;
    out.flashSize = 8388608U;
    out.psramSize = 2097152U;
    out.freeHeap = 196608U;
    out.sketchSizeUsed = 910000U;
    out.sketchSizeTotal = 1966080U;
    out.uptimeS = nowMs / 1000ULL;
    std::snprintf(out.macAddress, sizeof(out.macAddress), "AA:BB:CC:A1:B2:C3");
    std::snprintf(out.softApIp, sizeof(out.softApIp), "192.168.4.1");
    if (staConnected) {
      std::snprintf(out.staSsid, sizeof(out.staSsid), "%s", lastStaSsid.c_str());
      std::snprintf(out.localIp, sizeof(out.localIp), "192.168.1.42");
      out.rssi = -54;
    }
  }

  bool startSoftAp(const char* ssid, const char* password) noexcept override {
    ++startApCalls;
    if (failStartAp) {
      return false;
    }
    apActive = true;
    lastApSsid = (ssid != nullptr) ? ssid : "";
    lastApPass = (password != nullptr) ? password : "";
    return true;
  }

  void stopSoftAp() noexcept override {
    ++stopApCalls;
    apActive = false;
  }

  bool isSoftApActive() const noexcept override { return apActive; }

  void startStaConnect(const char* ssid, const char* password) noexcept override {
    ++startStaCalls;
    lastStaSsid = (ssid != nullptr) ? ssid : "";
    lastStaPass = (password != nullptr) ? password : "";
  }

  void disconnectSta() noexcept override {
    ++disconnectStaCalls;
    staConnected = false;
  }

  bool isStaConnected() const noexcept override { return staConnected; }

  std::size_t scanNetworks(WifiScanEntry* outList, std::size_t maxEntries) noexcept override {
    const std::size_t n =
        (scanResults.size() < maxEntries) ? scanResults.size() : maxEntries;
    for (std::size_t i = 0; i < n; ++i) {
      outList[i] = scanResults[i];
    }
    return n;
  }

  void pollPortalHttp(PortalRequestHandler handler, void* ctx) noexcept override {
    if (!apActive || handler == nullptr) {
      return;
    }
    while (!pendingReqs.empty()) {
      PendingReq next = pendingReqs.front();
      pendingReqs.pop_front();
      PortalHttpRequest req{};
      req.method = next.method;
      req.path = next.path;
      req.body = next.body;
      req.rawBodyBytes = (next.rawBodyBytes > 0) ? next.rawBodyBytes : next.body.size();
      PortalHttpResponse resp{};
      handler(req, resp, ctx);
      recordedStatuses.push_back(resp.statusCode);
      recordedBodies.emplace_back(resp.bodyView());
    }
  }

  void setPortalPort(std::uint16_t port) noexcept override { portalPort = port; }

  void log(LogLevel, const char* msg) noexcept override {
    if (msg != nullptr) {
      logs.emplace_back(msg);
    }
  }
};

// --- Minimal Mock MQTT Transport & Platform Hooks for ThingsLinkWiFiClear ---

struct PublishedFrame {
  std::string topic;
  std::string payload;
  std::uint8_t qos{0};
};

class MockMqttTransport final : public IMqttTransport {
 public:
  bool connected{false};
  int nextPacketId{1};
  std::vector<PublishedFrame> published;
  std::vector<std::pair<std::string, int>> subscribed;
  struct Queued {
    TransportEventType type{TransportEventType::Disconnected};
    int packetId{0};
    std::uint8_t grantedQos{1};
    std::string topic;
    std::string payload;
  };
  std::deque<Queued> events;

  Error connect(const MqttConnectConfig&) noexcept override { return Error::Ok; }
  void disconnect() noexcept override { connected = false; }
  bool isConnected() const noexcept override { return connected; }

  Error publish(std::string_view topic,
                const std::uint8_t* payload,
                std::size_t len,
                std::uint8_t qos,
                bool,
                int* outPacketId) noexcept override {
    const int pid = nextPacketId++;
    if (outPacketId != nullptr) {
      *outPacketId = pid;
    }
    published.push_back(PublishedFrame{
        std::string(topic),
        (payload != nullptr && len > 0)
            ? std::string(reinterpret_cast<const char*>(payload), len)
            : std::string{},
        qos});
    return Error::Ok;
  }

  Error subscribe(std::string_view topic, std::uint8_t, int* outPacketId) noexcept override {
    const int pid = nextPacketId++;
    if (outPacketId != nullptr) {
      *outPacketId = pid;
    }
    subscribed.emplace_back(std::string(topic), pid);
    return Error::Ok;
  }

  Error unsubscribe(std::string_view, int* outPacketId) noexcept override {
    if (outPacketId != nullptr) {
      *outPacketId = nextPacketId++;
    }
    return Error::Ok;
  }

  void poll(TransportEventCallback cb, void* ctx) noexcept override {
    while (!events.empty()) {
      Queued q = events.front();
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
};

struct MockMqttHooks {
  MockWifiPortalPlatform* wifiPlat{nullptr};
  std::uint8_t rngByte{0x33};
  std::vector<std::string> logs;

  PlatformHooks hooks() noexcept {
    PlatformHooks h{};
    h.monotonicMs = [](void* ctx) noexcept -> std::uint64_t {
      return static_cast<MockMqttHooks*>(ctx)->wifiPlat->nowMs;
    };
    h.fillRandom = [](std::uint8_t* buf, std::size_t len, void* ctx) noexcept -> bool {
      auto* self = static_cast<MockMqttHooks*>(ctx);
      for (std::size_t i = 0; i < len; ++i) {
        buf[i] = self->rngByte++;
      }
      return true;
    };
    h.wifiIsConnected = [](void* ctx) noexcept -> bool {
      return static_cast<MockMqttHooks*>(ctx)->wifiPlat->staConnected;
    };
    h.log = [](LogLevel, const char* msg, void* ctx) noexcept {
      if (msg != nullptr) {
        static_cast<MockMqttHooks*>(ctx)->logs.emplace_back(msg);
      }
    };
    h.ctx = this;
    return h;
  }
};

void driveMqttToReady(ThingsLinkMQTT& client,
                      MockMqttTransport& mqtt,
                      MockWifiPortalPlatform& plat) {
  client.loop();
  mqtt.events.push_back(MockMqttTransport::Queued{TransportEventType::Connected, 0, 1, "", ""});
  client.loop();
  for (const auto& sub : mqtt.subscribed) {
    mqtt.events.push_back(MockMqttTransport::Queued{
        TransportEventType::Subscribed, sub.second, 1, "", ""});
  }
  client.loop();

  // Extract 32-hex nonce from up/time/request and reply on down/time/reply.
  CHECK(!mqtt.published.empty());
  const std::string& reqPayload = mqtt.published.back().payload;
  const std::size_t pos = reqPayload.find("\"requestId\":\"");
  CHECK(pos != std::string::npos);
  const std::string nonce = reqPayload.substr(pos + 13, 32);
  plat.nowMs += 40;
  mqtt.events.push_back(MockMqttTransport::Queued{
      TransportEventType::Message,
      0,
      1,
      std::string("tc/v1/") + kProjectCode + "/" + kDeviceKey + "/down/time/reply",
      std::string("{\"requestId\":\"") + nonce +
          "\",\"serverTimeMs\":1775000000000,\"resolutionMs\":1}"});
  client.loop();
  CHECK(client.isReady());
}

WifiScanEntry makeScan(const char* ssid, int rssi, const char* auth) {
  WifiScanEntry e{};
  const std::size_t n = std::strlen(ssid);
  std::memcpy(e.ssid, ssid, n);
  e.ssid[n] = '\0';
  e.ssidLen = n;
  e.rssi = rssi;
  std::snprintf(e.auth, sizeof(e.auth), "%s", auth);
  return e;
}

// --- Test 1: Wi-Fi BLOB Codec, CRC32 & Read-Back Verification ---

void testWifiBlobAndStorage() {
  CHECK(isValidWifiSsid("HomeWiFi"));
  CHECK(isValidWifiSsid("UTF8_\xE5\xAE\xB6"));
  CHECK(!isValidWifiSsid(""));
  CHECK(!isValidWifiSsid("123456789012345678901234567890123"));  // 33 bytes
  CHECK(!isValidWifiSsid(std::string_view("bad\nssid", 8)));
  CHECK(isValidWifiPassword(""));
  CHECK(isValidWifiPassword(kWifiPassSecret));
  CHECK(!isValidWifiPassword(std::string(65, 'a')));
  CHECK(!isValidWifiPassword(std::string_view("bad\x01pass", 8)));

  CHECK(rssiToSignalQuality(-120) == 0);
  CHECK(rssiToSignalQuality(-100) == 0);
  CHECK(rssiToSignalQuality(-75) == 50);
  CHECK(rssiToSignalQuality(-50) == 100);
  CHECK(rssiToSignalQuality(-30) == 100);

  // Valid round-trip (with password)
  StoredWifiCredentials creds;
  std::snprintf(creds.ssid, sizeof(creds.ssid), "ThingsLink_Office");
  std::snprintf(creds.password, sizeof(creds.password), "%s", kWifiPassSecret);
  std::uint8_t blob[kWifiBlobBytes]{};
  std::size_t outLen = 0;
  CHECK(encodeWifiBlob(creds, blob, sizeof(blob), outLen) == Error::Ok);
  CHECK(outLen == kWifiBlobBytes);
  CHECK(blob[0] == 'T' && blob[1] == 'L' && blob[2] == 'W' && blob[3] == 'F');

  StoredWifiCredentials decoded;
  CHECK(decodeWifiBlob(blob, outLen, decoded) == Error::Ok);
  CHECK(std::string_view(decoded.ssid) == "ThingsLink_Office");
  CHECK(std::string_view(decoded.password) == kWifiPassSecret);

  // Valid round-trip (open network with empty password)
  StoredWifiCredentials openCreds;
  std::snprintf(openCreds.ssid, sizeof(openCreds.ssid), "CafeOpen");
  CHECK(encodeWifiBlob(openCreds, blob, sizeof(blob), outLen) == Error::Ok);
  CHECK(decodeWifiBlob(blob, outLen, decoded) == Error::Ok);
  CHECK(std::string_view(decoded.ssid) == "CafeOpen");
  CHECK(std::string_view(decoded.password).empty());

  // Negative BLOB cases: CRC flip, truncated, bad magic, bad version, buffer too small
  CHECK(encodeWifiBlob(creds, blob, kWifiBlobBytes - 1, outLen) == Error::BufferTooSmall);
  CHECK(encodeWifiBlob(creds, blob, sizeof(blob), outLen) == Error::Ok);

  std::uint8_t flipped[kWifiBlobBytes]{};
  std::memcpy(flipped, blob, sizeof(blob));
  flipped[20] ^= 0x04U;
  CHECK(decodeWifiBlob(flipped, sizeof(flipped), decoded) == Error::InvalidMessage);
  CHECK(decoded.ssid[0] == '\0' && decoded.password[0] == '\0');

  CHECK(decodeWifiBlob(blob, kWifiBlobBytes - 1, decoded) == Error::InvalidMessage);
  std::memcpy(flipped, blob, sizeof(blob));
  flipped[0] = 'X';
  CHECK(decodeWifiBlob(flipped, sizeof(flipped), decoded) == Error::InvalidMessage);
  std::memcpy(flipped, blob, sizeof(blob));
  flipped[4] = 99U;
  CHECK(decodeWifiBlob(flipped, sizeof(flipped), decoded) == Error::InvalidVersion);

  // High-level ThingsLinkWifiStorage save/load/clear + read-back bit-flip rejection
  MockWifiStorage storage;
  CHECK(ThingsLinkWifiStorage::load(storage, decoded) == StorageReadStatus::NotFound);

  storage.failSave = true;
  CHECK(ThingsLinkWifiStorage::save(storage, creds) == Error::StorageFailed);
  storage.failSave = false;

  storage.corruptReadBackBit = true;
  CHECK(ThingsLinkWifiStorage::save(storage, creds) == Error::StorageFailed);
  storage.corruptReadBackBit = false;

  CHECK(ThingsLinkWifiStorage::save(storage, creds) == Error::Ok);
  CHECK(ThingsLinkWifiStorage::load(storage, decoded) == StorageReadStatus::Found);
  CHECK(std::string_view(decoded.ssid) == "ThingsLink_Office");
  CHECK(std::string_view(decoded.password) == kWifiPassSecret);

  storage.ignoreClear = true;
  CHECK(ThingsLinkWifiStorage::clear(storage) == Error::StorageFailed);
  storage.ignoreClear = false;
  CHECK(ThingsLinkWifiStorage::clear(storage) == Error::Ok);
  CHECK(ThingsLinkWifiStorage::load(storage, decoded) == StorageReadStatus::NotFound);
}

// --- Test 2: Captive Portal HTML, Probes, All 6 JSON APIs & Zero-Secret Leak Audit ---

void testPortalRoutesAndZeroSecretAudit() {
  MockWifiPortalPlatform plat;
  MockWifiStorage storage;
  MockMqttTransport mqtt;
  MockMqttHooks mqttHooks;
  mqttHooks.wifiPlat = &plat;

  ThingsLinkMQTT client(&mqtt, mqttHooks.hooks());
  CHECK(client.configureV2Credentials(kMqttHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);
  client.enableDebuggingMessages(true);

  ThingsLinkWiFiManager mgr(&plat, &storage, "ThingsLink", "ApSecretPass99");
  mgr.linkMQTTClient(&client);
  mgr.enableDebuggingMessages(true);

  int apStartedCount = 0;
  int resetCount = 0;
  mgr.onApStarted([](void* ctx) { ++(*static_cast<int*>(ctx)); }, &apStartedCount);
  mgr.onConfigReset([](void* ctx) { ++(*static_cast<int*>(ctx)); }, &resetCount);

  CHECK(mgr.begin() == Error::Ok);
  CHECK(mgr.isPortalActive());
  CHECK(apStartedCount == 1);
  CHECK(mgr.getConfigPortalSsid() == "ThingsLink_A1B2C3");

  PortalHttpResponse resp{};

  // Root HTML page (no external CDN links)
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/", "", 0}, resp);
  CHECK(resp.statusCode == 200);
  CHECK(std::string_view(resp.contentType) == "text/html; charset=utf-8");
  CHECK(resp.noStore);
  CHECK(resp.bodyView().find("/api/wifilist") != std::string_view::npos);
  CHECK(resp.bodyView().find("/api/wifisave") != std::string_view::npos);
  CHECK(resp.bodyView().find("cdn.") == std::string_view::npos);

  // Captive portal probes -> 302 redirect to http://192.168.4.1/
  for (const char* probe : {"/generate_204", "/hotspot-detect.html", "/ncsi.txt",
                            "/connecttest.txt", "/fwlink"}) {
    mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, probe, "", 0}, resp);
    CHECK(resp.statusCode == 302);
    CHECK(std::string_view(resp.redirectLocation) == "http://192.168.4.1/");
  }

  // Save credentials via POST /api/wifisave (triggers STA connect)
  const std::string saveBody =
      std::string("{\"ssid\":\"CorpNet\",\"password\":\"") + kWifiPassSecret + "\",\"connect\":true}";
  mgr.handleHttpRequest(
      PortalHttpRequest{PortalHttpMethod::Post, "/api/wifisave", saveBody, saveBody.size()}, resp);
  CHECK(resp.statusCode == 200);
  CHECK(resp.noStore);
  CHECK(validateJson(resp.bodyView()) == Error::Ok);
  CHECK(resp.bodyView().find("\"ok\":true") != std::string_view::npos);
  CHECK(resp.bodyView().find("\"connecting\"") != std::string_view::npos);
  CHECK(resp.bodyView().find(kWifiPassSecret) == std::string_view::npos);
  CHECK(mgr.hasSavedCredentials());
  CHECK(mgr.getSavedSsid() == "CorpNet");
  CHECK(plat.lastStaSsid == "CorpNet");
  CHECK(plat.lastStaPass == kWifiPassSecret);

  // Collect all API responses for zero-secret audit
  std::vector<std::string> allApiResponses;
  allApiResponses.emplace_back(resp.bodyView());

  // 1. GET /api/info -> verify all 20 required public fields
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/info", "", 0}, resp);
  CHECK(resp.statusCode == 200);
  CHECK(resp.noStore);
  CHECK(std::string_view(resp.contentType) == "application/json; charset=utf-8");
  CHECK(validateJson(resp.bodyView()) == Error::Ok);
  const std::string infoBody(resp.bodyView());
  allApiResponses.push_back(infoBody);
  for (const char* field : {
           "\"device_key\"", "\"chip_id\"", "\"chip_model\"", "\"sdk_version\"",
           "\"core_or_idf_ver\"", "\"cpu_freq_mhz\"", "\"flash_size\"", "\"psram_size\"",
           "\"free_heap\"", "\"sketch_size_used\"", "\"sketch_size_total\"", "\"uptime_s\"",
           "\"mac_address\"", "\"soft_ap_ip\"", "\"wifi_connected\"", "\"sta_ssid\"",
           "\"local_ip\"", "\"rssi\"", "\"last_err\"", "\"provisioning_mode\""}) {
    CHECK(infoBody.find(field) != std::string::npos);
  }
  CHECK(infoBody.find(kDeviceKey) != std::string::npos);
  CHECK(infoBody.find("\"direct\"") != std::string::npos);

  // 2. GET /api/provisioning
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/provisioning", "", 0}, resp);
  CHECK(resp.statusCode == 200);
  CHECK(validateJson(resp.bodyView()) == Error::Ok);
  const std::string provBody(resp.bodyView());
  allApiResponses.push_back(provBody);
  CHECK(provBody.find("\"provisioning_mode\":\"direct\"") != std::string::npos);
  CHECK(provBody.find(kProjectCode) != std::string::npos);
  CHECK(provBody.find("ThingsLink_A1B2C3") != std::string::npos);
  CHECK(provBody.find("\"wifi_configured\":true") != std::string::npos);

  // 3. GET /api/wifistatus
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/wifistatus", "", 0}, resp);
  CHECK(resp.statusCode == 200);
  CHECK(validateJson(resp.bodyView()) == Error::Ok);
  const std::string statusBody(resp.bodyView());
  allApiResponses.push_back(statusBody);
  CHECK(statusBody.find("\"status\":\"connecting\"") != std::string::npos);
  CHECK(statusBody.find("\"portal_active\":true") != std::string::npos);

  // 4. POST /api/reset
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Post, "/api/reset", "", 0}, resp);
  CHECK(resp.statusCode == 200);
  CHECK(validateJson(resp.bodyView()) == Error::Ok);
  CHECK(resp.bodyView() == "{\"ok\":true}");
  CHECK(!mgr.hasSavedCredentials());
  CHECK(!storage.hasData);
  CHECK(resetCount == 1);
  CHECK(mgr.isPortalActive());  // Portal stays active to serve the reset response cleanly

  // Method & unknown path checks (405 / 404)
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Post, "/api/info", "", 0}, resp);
  CHECK(resp.statusCode == 405);
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/wifisave", "", 0}, resp);
  CHECK(resp.statusCode == 405);
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/reset", "", 0}, resp);
  CHECK(resp.statusCode == 405);
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/nonexistent", "", 0}, resp);
  CHECK(resp.statusCode == 404);

  // Also test /api/info with ProductSecret mode linked to verify zero product_secret leakage
  CHECK(client.configureProductSecret(kMqttHost, kApiHttps, kProjectCode, kProductKey,
                                      kProductSecret, false, kDeviceKey) == Error::Ok);
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/info", "", 0}, resp);
  CHECK(resp.statusCode == 200);
  CHECK(resp.bodyView().find("\"provisioning_mode\":\"product\"") != std::string_view::npos);
  allApiResponses.emplace_back(resp.bodyView());

  // STRICT ZERO-SECRET LEAK AUDIT across ALL HTTP responses and ALL debug logs
  const char* forbiddenSubstrings[] = {
      kAccessToken,
      kProjectKey,
      kProductSecret,
      kWifiPassSecret,
      "ApSecretPass99",
      "\"access_token\"",
      "\"project_key\"",
      "\"product_secret\"",
      "\"wifi_password\"",
  };
  for (const auto& body : allApiResponses) {
    for (const char* forbidden : forbiddenSubstrings) {
      CHECK(body.find(forbidden) == std::string::npos);
    }
  }
  for (const auto& line : plat.logs) {
    for (const char* forbidden : forbiddenSubstrings) {
      CHECK(line.find(forbidden) == std::string::npos);
    }
  }
}

// --- Test 3: GET /api/wifilist Deduplication, Sorting, Filtering & Escaping ---

void testWifiListDedupSortFilterAndEscape() {
  MockWifiPortalPlatform plat;
  MockWifiStorage storage;
  plat.scanResults = {
      makeScan("Office", -78, "WPA2"),
      makeScan("WeakNet", -98, "WPA2"),               // quality=4 < 8 -> filtered out
      makeScan("", -40, "OPEN"),                      // empty SSID -> filtered out
      makeScan("Office", -45, "WPA2_WPA3"),           // stronger duplicate -> replaces -78
      makeScan("Cafe \"A\"\\B\xE2\x98\x95", -60, "WPA3"),  // quotes + backslash + UTF-8
      makeScan("Lab5G", -52, "WPA2"),
  };

  ThingsLinkWiFiManager mgr(&plat, &storage);
  mgr.setMinimumSignalQuality(8);
  CHECK(mgr.begin() == Error::Ok);

  PortalHttpResponse resp{};
  mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/wifilist", "", 0}, resp);
  CHECK(resp.statusCode == 200);
  CHECK(resp.noStore);
  CHECK(validateJson(resp.bodyView()) == Error::Ok);

  const std::string body(resp.bodyView());
  CHECK(body.find("WeakNet") == std::string::npos);
  CHECK(body.find("-78") == std::string::npos);  // weaker duplicate discarded
  CHECK(body.find("-45") != std::string::npos);  // strongest duplicate kept
  CHECK(body.find("Cafe \\\"A\\\"\\\\B\xE2\x98\x95") != std::string::npos);

  // Verify descending RSSI order: Office (-45) -> Lab5G (-52) -> Cafe (-60)
  const std::size_t pOffice = body.find("\"Office\"");
  const std::size_t pLab = body.find("\"Lab5G\"");
  const std::size_t pCafe = body.find("\"Cafe ");
  CHECK(pOffice != std::string::npos && pLab != std::string::npos && pCafe != std::string::npos);
  CHECK(pOffice < pLab && pLab < pCafe);
}

// --- Test 4: POST /api/wifisave Strict Negative Cases ---

void testWifiSaveNegativeCases() {
  MockWifiPortalPlatform plat;
  MockWifiStorage storage;
  ThingsLinkWiFiManager mgr(&plat, &storage);
  CHECK(mgr.begin() == Error::Ok);

  PortalHttpResponse resp{};
  auto postSave = [&](std::string_view body, std::size_t rawLen = 0) {
    mgr.handleHttpRequest(
        PortalHttpRequest{PortalHttpMethod::Post, "/api/wifisave", body,
                          rawLen > 0 ? rawLen : body.size()},
        resp);
  };

  // Duplicate keys (literal & \u-escaped)
  postSave("{\"ssid\":\"NetA\",\"ssid\":\"NetB\"}");
  CHECK(resp.statusCode == 400);
  postSave("{\"ssid\":\"NetA\",\"\\u0073sid\":\"NetB\"}");
  CHECK(resp.statusCode == 400);

  // Oversized payload (> 512 B)
  const std::string huge(520, 'a');
  postSave(huge, huge.size());
  CHECK(resp.statusCode == 413);
  postSave("{\"ssid\":\"ok\"}", 600);
  CHECK(resp.statusCode == 413);

  // Empty SSID, >32 B SSID, >64 B password, missing SSID
  postSave("{\"ssid\":\"\",\"password\":\"12345678\"}");
  CHECK(resp.statusCode == 400);
  postSave(std::string("{\"ssid\":\"") + std::string(33, 'x') + "\"}");
  CHECK(resp.statusCode == 400);
  postSave(std::string("{\"ssid\":\"ok\",\"password\":\"") + std::string(65, 'p') + "\"}");
  CHECK(resp.statusCode == 400);
  postSave("{\"password\":\"12345678\"}");
  CHECK(resp.statusCode == 400);

  // Type mismatches, unknown fields, trailing garbage
  postSave("{\"ssid\":123}");
  CHECK(resp.statusCode == 400);
  postSave("{\"ssid\":\"ok\",\"password\":123}");
  CHECK(resp.statusCode == 400);
  postSave("{\"ssid\":\"ok\",\"password\":null}");
  CHECK(resp.statusCode == 400);
  postSave("{\"ssid\":\"ok\",\"connect\":\"true\"}");
  CHECK(resp.statusCode == 400);
  postSave("{\"ssid\":\"ok\",\"extra\":1}");
  CHECK(resp.statusCode == 400);
  postSave("{\"ssid\":\"ok\"} trailing");
  CHECK(resp.statusCode == 400);
  postSave("[\"ssid\"]");
  CHECK(resp.statusCode == 400);

  // Storage failure & silent read-back bit flip -> HTTP 500
  storage.failSave = true;
  postSave("{\"ssid\":\"GoodNet\",\"password\":\"12345678\"}");
  CHECK(resp.statusCode == 500);
  CHECK(resp.bodyView().find("storage_failed") != std::string_view::npos);
  storage.failSave = false;

  storage.corruptReadBackBit = true;
  postSave("{\"ssid\":\"GoodNet\",\"password\":\"12345678\"}");
  CHECK(resp.statusCode == 500);
  storage.corruptReadBackBit = false;
  CHECK(!mgr.hasSavedCredentials());
}

// --- Test 5: Anti-Accidental-AP Outage Backoff, Timeout, Corrupted Storage & Save Flow ---

void testAntiAccidentalApAndLifecycle() {
  // 5a. Saved credentials + 10-minute router outage -> background retry ONLY, SoftAP NEVER opens!
  {
    MockWifiPortalPlatform plat;
    MockWifiStorage storage;
    StoredWifiCredentials saved;
    std::snprintf(saved.ssid, sizeof(saved.ssid), "HomeRouter");
    std::snprintf(saved.password, sizeof(saved.password), "%s", kWifiPassSecret);
    CHECK(ThingsLinkWifiStorage::save(storage, saved) == Error::Ok);

    ThingsLinkWiFiManager mgr(&plat, &storage);
    mgr.setConnectTimeout(15);
    CHECK(mgr.begin() == Error::Ok);
    CHECK(!mgr.isPortalActive());
    CHECK(plat.startApCalls == 0);
    CHECK(plat.startStaCalls == 1);
    CHECK(mgr.hasSavedCredentials());

    // Simulate 10 full minutes (600s) of router outage in 1s increments.
    for (int sec = 0; sec < 600; ++sec) {
      plat.nowMs += 1000ULL;
      mgr.process();
      CHECK(!mgr.isPortalActive());
    }
    CHECK(plat.startApCalls == 0);          // SoftAP NEVER reopened!
    CHECK(plat.startStaCalls >= 10);        // Repeatedly retried in background
    CHECK(plat.disconnectStaCalls >= 9);    // Timed out and disconnected before backoff

    // Router comes back online -> STA connects, retry counter resets, still no AP
    plat.staConnected = true;
    plat.nowMs += 1000ULL;
    mgr.process();
    CHECK(!mgr.isPortalActive());
    CHECK(mgr.wifiRetryAttempts() == 0U);

    // Explicit resetSettings() clears storage and opens SoftAP
    int resetEvents = 0;
    mgr.onConfigReset([](void* ctx) { ++(*static_cast<int*>(ctx)); }, &resetEvents);
    CHECK(mgr.resetSettings() == Error::Ok);
    CHECK(resetEvents == 1);
    CHECK(!mgr.hasSavedCredentials());
    CHECK(!storage.hasData);
    CHECK(mgr.isPortalActive());
    CHECK(plat.startApCalls == 1);
  }

  // 5b. Corrupted storage on begin() -> reports StorageFailed, does NOT silently erase storage
  {
    MockWifiPortalPlatform plat;
    MockWifiStorage storage;
    storage.hasData = true;
    storage.blob.assign(kWifiBlobBytes, 0xFFU);  // Corrupted BLOB

    ThingsLinkWiFiManager mgr(&plat, &storage);
    CHECK(mgr.begin() == Error::StorageFailed);
    CHECK(mgr.getLastError() == Error::StorageFailed);
    CHECK(storage.clearCalls == 0);  // NEVER silently erased!
    CHECK(mgr.isPortalActive());
  }

  // 5c. Portal timeout refresh on wifisave, default 3000ms close grace period, and 0ms immediate close
  {
    MockWifiPortalPlatform plat;
    MockWifiStorage storage;
    ThingsLinkWiFiManager mgr(&plat, &storage);
    mgr.setConfigPortalTimeout(60);
    mgr.setConnectTimeout(10);

    int savedCallbacks = 0;
    mgr.onSaveConfig([](void* ctx) { ++(*static_cast<int*>(ctx)); }, &savedCallbacks);

    CHECK(mgr.begin() == Error::Ok);
    CHECK(mgr.isPortalActive());

    // Advance 55s (near 60s timeout) and submit wifisave -> refreshes portal timeout window!
    plat.nowMs += 55000ULL;
    plat.pendingReqs.push_back({PortalHttpMethod::Post, "/api/wifisave",
                                "{\"ssid\":\"BadPassNet\",\"password\":\"wrongpass\",\"connect\":true}", 0});
    mgr.process();
    CHECK(plat.recordedStatuses.back() == 200);
    CHECK(mgr.staStatus() == PortalStaStatus::Connecting);

    // 10s later (total 65s since portal start, 10s since save) -> connect fails, portal STILL active!
    plat.nowMs += 10500ULL;
    mgr.process();
    CHECK(mgr.staStatus() == PortalStaStatus::Failed);
    CHECK(mgr.isPortalActive());
    CHECK(savedCallbacks == 0);

    // Retry submit succeeds -> STA connects -> portal stays open during 3000ms grace period!
    plat.pendingReqs.push_back({PortalHttpMethod::Post, "/api/wifisave",
                                "{\"ssid\":\"GoodNet\",\"password\":\"rightpass\",\"connect\":true}", 0});
    mgr.process();
    plat.staConnected = true;
    plat.nowMs += 500ULL;
    mgr.process();
    CHECK(mgr.isPortalActive());       // Still active during default 3000ms grace period
    CHECK(savedCallbacks == 1);        // Fired once on connect
    CHECK(mgr.getSavedSsid() == "GoodNet");

    // Client polls GET /api/wifistatus during grace period and sees "connected" + local_ip!
    PortalHttpResponse statusResp{};
    mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/wifistatus", "", 0},
                          statusResp);
    CHECK(statusResp.statusCode == 200);
    CHECK(statusResp.bodyView().find("\"status\":\"connected\"") != std::string_view::npos);
    CHECK(statusResp.bodyView().find("\"local_ip\":\"192.168.1.42\"") != std::string_view::npos);

    // Mid-grace (2000ms elapsed): still open, onSaveConfig not duplicated
    plat.nowMs += 2000ULL;
    mgr.process();
    CHECK(mgr.isPortalActive());
    CHECK(savedCallbacks == 1);

    // Grace period elapsed (3000ms total): SoftAP closes automatically!
    plat.nowMs += 1000ULL;
    mgr.process();
    CHECK(!mgr.isPortalActive());
    CHECK(savedCallbacks == 1);

    // Verify setPortalCloseGraceMs(0) closes SoftAP immediately upon STA connect
    mgr.setPortalCloseGraceMs(0U);
    plat.staConnected = false;
    CHECK(mgr.startConfigPortal() == Error::Ok);
    CHECK(mgr.isPortalActive());
    plat.pendingReqs.push_back({PortalHttpMethod::Post, "/api/wifisave",
                                "{\"ssid\":\"FastCloseNet\",\"password\":\"rightpass\",\"connect\":true}", 0});
    mgr.process();
    plat.staConnected = true;
    plat.nowMs += 200ULL;
    mgr.process();
    CHECK(!mgr.isPortalActive());
    CHECK(savedCallbacks == 2);

    // Re-open portal explicitly and let 60s timeout close it automatically
    CHECK(mgr.startConfigPortal() == Error::Ok);
    CHECK(mgr.isPortalActive());
    plat.nowMs += 60000ULL;
    mgr.process();
    CHECK(!mgr.isPortalActive());
  }

  // 5d. breakAfterConfig with connect=false honors close grace period (both default 3000ms and 0ms)
  {
    MockWifiPortalPlatform plat;
    MockWifiStorage storage;
    ThingsLinkWiFiManager mgr(&plat, &storage);
    mgr.setBreakAfterConfig(true);
    int savedCb = 0;
    mgr.onSaveConfig([](void* ctx) { ++(*static_cast<int*>(ctx)); }, &savedCb);

    CHECK(mgr.begin() == Error::Ok);
    PortalHttpResponse resp{};
    mgr.handleHttpRequest(
        PortalHttpRequest{PortalHttpMethod::Post, "/api/wifisave",
                          "{\"ssid\":\"DeferredNet\",\"password\":\"\",\"connect\":false}", 56},
        resp);
    CHECK(resp.statusCode == 200);
    CHECK(resp.bodyView().find("\"saved\"") != std::string_view::npos);
    CHECK(mgr.isPortalActive());
    mgr.process();
    CHECK(mgr.isPortalActive());  // Waiting for 3000ms grace
    CHECK(savedCb == 1);
    plat.nowMs += 3000ULL;
    mgr.process();
    CHECK(!mgr.isPortalActive());
    CHECK(savedCb == 1);

    // With graceMs = 0, closes on the very next process() tick
    mgr.setPortalCloseGraceMs(0U);
    CHECK(mgr.startConfigPortal() == Error::Ok);
    mgr.handleHttpRequest(
        PortalHttpRequest{PortalHttpMethod::Post, "/api/wifisave",
                          "{\"ssid\":\"DeferredFast\",\"password\":\"\",\"connect\":false}", 57},
        resp);
    CHECK(resp.statusCode == 200);
    mgr.process();
    CHECK(!mgr.isPortalActive());
    CHECK(savedCb == 2);
  }
}

// --- Test 6: ThingsLinkWiFiClear Strict Top-Level Matching & Delayed Reset ---

void testWifiClearPositiveAndNegative() {
  // Static matcher unit tests
  CHECK(ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"wifi_clear\":true}"));
  CHECK(ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"relay\":false,\"wifi_clear\":true}"));
  CHECK(ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"\\u0077ifi_clear\":true}"));
  CHECK(!ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"wifi_clear\":false}"));
  CHECK(!ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"wifi_clear\":\"true\"}"));
  CHECK(!ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"wifi_clear\":1}"));
  CHECK(!ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"nested\":{\"wifi_clear\":true}}"));
  CHECK(!ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"arr\":[{\"wifi_clear\":true}]}"));
  CHECK(!ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"relay\":true}"));
  CHECK(!ThingsLinkWiFiClear::hasTopLevelWifiClearTrue("{\"wifi_clear\":true,\"wifi_clear\":true}"));

  // Full end-to-end MQTT downlink -> ThingsLinkWiFiClear -> delayed resetSettings()
  MockWifiPortalPlatform plat;
  MockWifiStorage storage;
  StoredWifiCredentials saved;
  std::snprintf(saved.ssid, sizeof(saved.ssid), "ProdRouter");
  std::snprintf(saved.password, sizeof(saved.password), "%s", kWifiPassSecret);
  CHECK(ThingsLinkWifiStorage::save(storage, saved) == Error::Ok);

  MockMqttTransport mqtt;
  MockMqttHooks mqttHooks;
  mqttHooks.wifiPlat = &plat;
  ThingsLinkMQTT client(&mqtt, mqttHooks.hooks());
  CHECK(client.configureV2Credentials(kMqttHost, kAccessToken, kProjectKey, kDeviceKey) == Error::Ok);

  ThingsLinkWiFiManager mgr(&plat, &storage);
  mgr.linkMQTTClient(&client);
  plat.staConnected = true;
  CHECK(mgr.begin() == Error::Ok);
  CHECK(!mgr.isPortalActive());

  driveMqttToReady(client, mqtt, plat);
  const std::size_t pubBefore = mqtt.published.size();

  int afterClearCalls = 0;
  int businessPropCalls = 0;
  ThingsLinkWiFiClear wifiClear(
      client, mgr,
      [](void* ctx) { ++(*static_cast<int*>(ctx)); },
      &afterClearCalls,
      1500ULL);

  struct ChainCtx {
    ThingsLinkWiFiClear* clear;
    int* businessCount;
  } chainCtx{&wifiClear, &businessPropCalls};

  client.onPropertySet(
      [](const PropertySetEvent& ev, void* ctx) {
        auto* c = static_cast<ChainCtx*>(ctx);
        if (c->clear->handlePropertySet(ev)) {
          return;
        }
        ++(*c->businessCount);
      },
      &chainCtx);

  const std::string propSetTopic =
      std::string("tc/v1/") + kProjectCode + "/" + kDeviceKey + "/down/property/set";

  // Negative cases: false, string "true", nested object -> passed through to business callback!
  auto pushPropSet = [&](const char* reqUuid, const char* propsJson) {
    mqtt.events.push_back(MockMqttTransport::Queued{
        TransportEventType::Message,
        0,
        1,
        propSetTopic,
        std::string("{\"requestId\":\"") + reqUuid +
            "\",\"targetDeviceKey\":\"" + kDeviceKey +
            "\",\"properties\":" + propsJson + ",\"attempt\":1}"});
    client.loop();
  };

  pushPropSet("01993c89-7b21-7001-8f90-aabbccddeeff", "{\"wifi_clear\":false}");
  pushPropSet("01993c89-7b21-7002-8f90-aabbccddeeff", "{\"wifi_clear\":\"true\"}");
  pushPropSet("01993c89-7b21-7003-8f90-aabbccddeeff", "{\"nested\":{\"wifi_clear\":true}}");
  CHECK(businessPropCalls == 3);
  CHECK(!wifiClear.isPending());
  CHECK(mqtt.published.size() == pubBefore);
  CHECK(mgr.hasSavedCredentials());

  // Positive case: top-level {"wifi_clear":true}
  pushPropSet("01993c89-7b21-7004-8f90-aabbccddeeff", "{\"wifi_clear\":true}");
  CHECK(businessPropCalls == 3);
  CHECK(wifiClear.isPending());
  CHECK(mqtt.published.size() == pubBefore + 1);
  CHECK(mqtt.published.back().topic ==
        std::string("tc/v1/") + kProjectCode + "/" + kDeviceKey + "/up/property/set/reply");
  CHECK(mqtt.published.back().qos == 1U);
  CHECK(mqtt.published.back().payload.find("\"status\":\"SUCCESS\"") != std::string::npos);
  CHECK(mqtt.published.back().payload.find("\"wifi_clear\":true") != std::string::npos);

  // Not yet cleared before delay elapses (gives QoS 1 reply time to flush)
  plat.nowMs += 1000ULL;
  client.loop();
  CHECK(mgr.hasSavedCredentials());
  CHECK(afterClearCalls == 0);

  // Distinct requestId arriving while pending gets a clean SUCCESS reply without double-scheduling reset
  pushPropSet("01993c89-7b21-7005-8f90-aabbccddeeff", "{\"wifi_clear\":true}");
  CHECK(mqtt.published.size() == pubBefore + 2);
  CHECK(mqtt.published.back().payload.find("\"requestId\":\"01993c89-7b21-7005-8f90-aabbccddeeff\"") !=
        std::string::npos);
  CHECK(mqtt.published.back().payload.find("\"status\":\"SUCCESS\"") != std::string::npos);

  // After 1500ms total delay -> executes resetSettings() + afterClearCb ONCE and opens SoftAP!
  const int clearsBefore = storage.clearCalls;
  plat.nowMs += 600ULL;
  client.loop();
  CHECK(!wifiClear.isPending());
  CHECK(!mgr.hasSavedCredentials());
  CHECK(!storage.hasData);
  CHECK(mgr.isPortalActive());
  CHECK(afterClearCalls == 1);
  CHECK(storage.clearCalls == clearsBefore + 1);

  // Advancing further confirms no second reset was scheduled
  plat.nowMs += 3000ULL;
  client.loop();
  CHECK(afterClearCalls == 1);
  CHECK(storage.clearCalls == clearsBefore + 1);
}

// --- Test 7: Cold-Boot Provisioning Identity Exposure & SoftAP WPA2 Password Validation ---

void testColdBootProvisioningInfoAndWpa2Validation() {
  // 7a. Cold-boot ProjectCertificate & ProductSecret expose public device_key & project_code
  //     in /api/info and /api/provisioning with zero secret leakage.
  {
    MockWifiPortalPlatform plat;
    MockWifiStorage storage;
    MockMqttTransport mqtt;
    MockMqttHooks mqttHooks;
    mqttHooks.wifiPlat = &plat;
    ThingsLinkMQTT client(&mqtt, mqttHooks.hooks());
    ThingsLinkWiFiManager mgr(&plat, &storage);
    mgr.linkMQTTClient(&client);
    CHECK(mgr.begin() == Error::Ok);

    // ProjectCertificate mode before any HTTPS/MQTT connection
    CHECK(client.configureProjectCertificate(kMqttHost, kApiHttps, kProjectKey, kDeviceKey) ==
          Error::Ok);
    CHECK(client.getDeviceKey() == kDeviceKey);
    CHECK(client.getProjectCode() == kProjectCode);

    PortalHttpResponse infoResp{};
    PortalHttpResponse provResp{};
    mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/info", "", 0}, infoResp);
    mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/provisioning", "", 0},
                          provResp);
    CHECK(infoResp.statusCode == 200);
    CHECK(provResp.statusCode == 200);
    CHECK(infoResp.bodyView().find(std::string("\"device_key\":\"") + kDeviceKey + "\"") !=
          std::string_view::npos);
    CHECK(provResp.bodyView().find(std::string("\"device_key\":\"") + kDeviceKey + "\"") !=
          std::string_view::npos);
    CHECK(provResp.bodyView().find(std::string("\"project_code\":\"") + kProjectCode + "\"") !=
          std::string_view::npos);
    CHECK(infoResp.bodyView().find(kProjectKey) == std::string_view::npos);
    CHECK(provResp.bodyView().find(kProjectKey) == std::string_view::npos);

    // ProductSecret mode before any HTTPS/MQTT connection
    CHECK(client.configureProductSecret(kMqttHost, kApiHttps, kProjectCode, kProductKey,
                                        kProductSecret, false, kDeviceKey) == Error::Ok);
    CHECK(client.getDeviceKey() == kDeviceKey);
    CHECK(client.getProjectCode() == kProjectCode);

    mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/info", "", 0}, infoResp);
    mgr.handleHttpRequest(PortalHttpRequest{PortalHttpMethod::Get, "/api/provisioning", "", 0},
                          provResp);
    CHECK(infoResp.statusCode == 200);
    CHECK(provResp.statusCode == 200);
    CHECK(infoResp.bodyView().find(std::string("\"device_key\":\"") + kDeviceKey + "\"") !=
          std::string_view::npos);
    CHECK(provResp.bodyView().find(std::string("\"device_key\":\"") + kDeviceKey + "\"") !=
          std::string_view::npos);
    CHECK(provResp.bodyView().find(std::string("\"project_code\":\"") + kProjectCode + "\"") !=
          std::string_view::npos);
    CHECK(infoResp.bodyView().find(kProductSecret) == std::string_view::npos);
    CHECK(provResp.bodyView().find(kProductSecret) == std::string_view::npos);

    // clearCredentials() clears both runtime and provisioning public fields cleanly
    client.clearCredentials();
    CHECK(client.getDeviceKey().empty());
    CHECK(client.getProjectCode().empty());
  }

  // 7b. SoftAP WPA2 passphrase validation: reject 1..7 B, >=64 B, control chars; allow empty, 8 B, 63 B
  {
    MockWifiPortalPlatform plat;
    MockWifiStorage storage;

    // 7-byte short password rejected (never falls back to open AP!)
    ThingsLinkWiFiManager shortPass(&plat, &storage, "TL", "1234567");
    CHECK(shortPass.begin() == Error::InvalidCredentials);
    CHECK(shortPass.getLastError() == Error::InvalidCredentials);
    CHECK(!shortPass.isPortalActive());
    CHECK(plat.startApCalls == 0);

    // 64-byte oversized password rejected
    const std::string pass64(64, 'a');
    ThingsLinkWiFiManager longPass(&plat, &storage, "TL", pass64.c_str());
    CHECK(longPass.startConfigPortal() == Error::InvalidCredentials);
    CHECK(!longPass.isPortalActive());
    CHECK(plat.startApCalls == 0);

    // Control-char password rejected
    ThingsLinkWiFiManager ctrlPass(&plat, &storage, "TL", "valid\npass12");
    CHECK(ctrlPass.startConfigPortal() == Error::InvalidCredentials);
    CHECK(!ctrlPass.isPortalActive());
    CHECK(plat.startApCalls == 0);

    // Valid 8-byte password succeeds
    ThingsLinkWiFiManager pass8(&plat, &storage, "TL", "12345678");
    CHECK(pass8.startConfigPortal() == Error::Ok);
    CHECK(pass8.isPortalActive());
    CHECK(plat.startApCalls == 1);
    CHECK(plat.lastApPass == "12345678");
    pass8.stopConfigPortal();

    // Valid 63-byte password succeeds
    const std::string pass63(63, 'z');
    ThingsLinkWiFiManager passMax(&plat, &storage, "TL", pass63.c_str());
    CHECK(passMax.startConfigPortal() == Error::Ok);
    CHECK(passMax.isPortalActive());
    CHECK(plat.startApCalls == 2);
    CHECK(plat.lastApPass == pass63);
    passMax.stopConfigPortal();

    // Empty string / nullptr explicitly starts open AP
    ThingsLinkWiFiManager openAp(&plat, &storage, "TL", "");
    CHECK(openAp.startConfigPortal() == Error::Ok);
    CHECK(openAp.isPortalActive());
    CHECK(plat.startApCalls == 3);
    CHECK(plat.lastApPass.empty());
  }
}

// --- Test 8: Pure C++17 Portal HTTP/1.1 Head Parser & Captive DNS Responder ---

void testPortalHttpHeadAndCaptiveDnsHelpers() {
  // 8a. HTTP GET with query string stripped
  {
    ParsedPortalHttpHead head{};
    const std::string raw = "GET /api/info?foo=1 HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n";
    CHECK(parsePortalHttpHead(raw, kMaxPortalPathBytes, head) == PortalHttpParseStatus::Ok);
    CHECK(head.method == PortalHttpMethod::Get);
    CHECK(std::string_view(raw).substr(head.pathOffset, head.pathLen) == "/api/info");
    CHECK(head.headerEndOffset == raw.size());
    CHECK(!head.hasContentLength);
  }

  // 8b. HTTP POST with case-insensitive Content-Length & body
  {
    ParsedPortalHttpHead head{};
    const std::string raw =
        "POST /api/wifisave HTTP/1.1\r\nHost: 192.168.4.1\r\n"
        "cOnTeNt-LeNgTh: 29\r\nContent-Type: application/json\r\n\r\n"
        "{\"ssid\":\"Lab\",\"password\":\"123\"}";
    CHECK(parsePortalHttpHead(raw, kMaxPortalPathBytes, head) == PortalHttpParseStatus::Ok);
    CHECK(head.method == PortalHttpMethod::Post);
    CHECK(std::string_view(raw).substr(head.pathOffset, head.pathLen) == "/api/wifisave");
    CHECK(head.hasContentLength);
    CHECK(head.contentLength == 29U);
  }

  // 8c. Overlong URI -> UriTooLong (414), conflicting Content-Length / chunked POST -> BadRequest
  {
    ParsedPortalHttpHead head{};
    const std::string longPath = "/" + std::string(kMaxPortalPathBytes + 5U, 'a');
    const std::string raw = "GET " + longPath + " HTTP/1.1\r\n\r\n";
    CHECK(parsePortalHttpHead(raw, kMaxPortalPathBytes, head) == PortalHttpParseStatus::UriTooLong);

    const std::string dupCl =
        "POST /api/wifisave HTTP/1.1\r\nContent-Length: 10\r\nContent-Length: 20\r\n\r\n";
    CHECK(parsePortalHttpHead(dupCl, kMaxPortalPathBytes, head) ==
          PortalHttpParseStatus::BadRequest);

    const std::string chunked =
        "POST /api/wifisave HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n";
    CHECK(parsePortalHttpHead(chunked, kMaxPortalPathBytes, head) ==
          PortalHttpParseStatus::BadRequest);

    const std::string incomplete = "GET /api/info HTTP/1.1\r\nHost: x\r\n";
    CHECK(parsePortalHttpHead(incomplete, kMaxPortalPathBytes, head) ==
          PortalHttpParseStatus::Incomplete);
  }

  // 8d. Captive DNS A query -> answers with softApIp; AAAA query -> NODATA; malformed -> 0
  {
    const std::uint8_t apIp[4] = {192, 168, 4, 1};
    // Query for "a.b" (type A=1, class IN=1)
    const std::uint8_t queryA[] = {
        0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 'a',  0x01, 'b',  0x00, 0x00, 0x01, 0x00, 0x01};
    std::uint8_t reply[512]{};
    const std::size_t n = buildCaptiveDnsReply(queryA, sizeof(queryA), apIp, reply, sizeof(reply));
    CHECK(n == sizeof(queryA) + 16U);
    CHECK(reply[0] == 0x12U && reply[1] == 0x34U);
    CHECK((reply[2] & 0x84U) == 0x84U);
    CHECK(reply[6] == 0x00U && reply[7] == 0x01U);  // ANCOUNT == 1
    CHECK(reply[n - 4U] == 192U && reply[n - 3U] == 168U &&
          reply[n - 2U] == 4U && reply[n - 1U] == 1U);

    // AAAA query (type 28) -> NODATA (ANCOUNT == 0)
    std::uint8_t queryAAAA[sizeof(queryA)]{};
    std::memcpy(queryAAAA, queryA, sizeof(queryA));
    queryAAAA[sizeof(queryA) - 3U] = 0x1CU;
    const std::size_t n6 =
        buildCaptiveDnsReply(queryAAAA, sizeof(queryAAAA), apIp, reply, sizeof(reply));
    CHECK(n6 == sizeof(queryAAAA));
    CHECK(reply[6] == 0x00U && reply[7] == 0x00U);

    // Truncated / response packet / compression-pointer question -> rejected (0)
    CHECK(buildCaptiveDnsReply(queryA, 11U, apIp, reply, sizeof(reply)) == 0U);
    std::uint8_t qrResp[sizeof(queryA)]{};
    std::memcpy(qrResp, queryA, sizeof(queryA));
    qrResp[2] = 0x80U;
    CHECK(buildCaptiveDnsReply(qrResp, sizeof(qrResp), apIp, reply, sizeof(reply)) == 0U);
    std::uint8_t badPtr[sizeof(queryA)]{};
    std::memcpy(badPtr, queryA, sizeof(queryA));
    badPtr[12] = 0xC0U;
    CHECK(buildCaptiveDnsReply(badPtr, sizeof(badPtr), apIp, reply, sizeof(reply)) == 0U);
  }
}

}  // namespace

int main() {
  testWifiBlobAndStorage();
  testPortalRoutesAndZeroSecretAudit();
  testWifiListDedupSortFilterAndEscape();
  testWifiSaveNegativeCases();
  testAntiAccidentalApAndLifecycle();
  testWifiClearPositiveAndNegative();
  testColdBootProvisioningInfoAndWpa2Validation();
  testPortalHttpHeadAndCaptiveDnsHelpers();

  std::printf("[SUITE] test_wifi_manager: passed=%d failed=%d\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
