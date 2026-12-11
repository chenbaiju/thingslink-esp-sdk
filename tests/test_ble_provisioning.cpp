#include "ThingsLink.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace thingslink::esp;

int gPassed = 0;
int gFailed = 0;

void check(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
  }
}

#define EXPECT_TRUE(x) check((x), #x, __LINE__)
#define EXPECT_FALSE(x) check(!(x), "!(" #x ")", __LINE__)
#define EXPECT_EQ(a, b) check((a) == (b), #a " == " #b, __LINE__)

// --- In-memory IWiFiStorage mock ---

class MockWifiStorage final : public IWiFiStorage {
 public:
  bool present{false};
  std::vector<std::uint8_t> blob{};
  bool failNextSave{false};
  int saveCalls{0};
  int clearCalls{0};

  StorageReadStatus loadBlob(std::uint8_t* outBuf,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept override {
    outLen = 0U;
    if (!present) {
      return StorageReadStatus::NotFound;
    }
    if (blob.size() > outCap) {
      return StorageReadStatus::Error;
    }
    if (!blob.empty()) {
      std::memcpy(outBuf, blob.data(), blob.size());
    }
    outLen = blob.size();
    return StorageReadStatus::Found;
  }

  Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept override {
    ++saveCalls;
    if (failNextSave) {
      failNextSave = false;
      return Error::StorageFailed;
    }
    blob.assign(data, data + len);
    present = true;
    return Error::Ok;
  }

  Error clearBlob() noexcept override {
    ++clearCalls;
    blob.clear();
    present = false;
    return Error::Ok;
  }
};

// --- Mock SoftAP platform for mutual-exclusion tests ---

class MockSoftApPlatform final : public IWiFiPortalPlatform {
 public:
  std::uint64_t nowMs{1000ULL};
  bool apActive{false};
  int startApCalls{0};
  int stopApCalls{0};

  std::uint64_t monotonicMs() noexcept override { return nowMs; }
  bool getChipSuffix(char* out, std::size_t cap) noexcept override {
    if (out == nullptr || cap < 7U) return false;
    std::memcpy(out, "A1B2C3", 7U);
    return true;
  }
  void getDiagnostics(DeviceDiagnostics& out) noexcept override { out.clear(); }
  bool startSoftAp(const char*, const char*) noexcept override {
    ++startApCalls;
    apActive = true;
    return true;
  }
  void stopSoftAp() noexcept override {
    ++stopApCalls;
    apActive = false;
  }
  bool isSoftApActive() const noexcept override { return apActive; }
  void startStaConnect(const char*, const char*) noexcept override {}
  void disconnectSta() noexcept override {}
  bool isStaConnected() const noexcept override { return false; }
  std::size_t scanNetworks(WifiScanEntry*, std::size_t) noexcept override { return 0U; }
  void pollPortalHttp(PortalRequestHandler, void*) noexcept override {}
};

// --- Mock BLE platform exercising endpoint hooks, event queue, retry & memory policy ---

class MockBlePlatform final : public IBleProvisioningPlatform {
 public:
  bool supported{true};
  std::uint64_t nowMs{5000ULL};
  std::string instanceId{"D4E5F6"};
  std::string chipFamily{"esp32s3"};

  bool active{false};
  bool btMemReleased{false};
  BleMemoryPolicy lastPolicy{BleMemoryPolicy::KeepReusable};
  std::string lastServiceName{};
  std::string lastPop{};
  std::uint8_t lastUuid[16]{};
  BleEndpointHooks hooks{};

  int startCalls{0};
  int stopCalls{0};
  int releaseBtCalls{0};
  bool releaseBtResult{true};
  int resetFailureCalls{0};
  int resetProvCalls{0};

  std::vector<BlePlatformEvent> queue{};
  std::vector<std::string> logs{};

  bool isSupported() const noexcept override { return supported; }
  std::uint64_t monotonicMs() noexcept override { return nowMs; }
  bool getInstanceId(char* out, std::size_t cap) noexcept override {
    if (out == nullptr || cap < instanceId.size() + 1U) return false;
    std::memcpy(out, instanceId.c_str(), instanceId.size() + 1U);
    return true;
  }
  const char* getChipFamily() const noexcept override { return chipFamily.c_str(); }

  Error startBleProvisioning(const char* serviceName,
                             const char* pop,
                             const std::uint8_t uuid128[16],
                             BleMemoryPolicy memoryPolicy,
                             const BleEndpointHooks& epHooks) noexcept override {
    if (btMemReleased) return Error::Unsupported;
    ++startCalls;
    active = true;
    lastPolicy = memoryPolicy;
    lastServiceName = (serviceName != nullptr) ? serviceName : "";
    lastPop = (pop != nullptr) ? pop : "";
    std::memcpy(lastUuid, uuid128, 16U);
    hooks = epHooks;
    return Error::Ok;
  }

  void stopBleProvisioning() noexcept override {
    ++stopCalls;
    active = false;
    hooks = BleEndpointHooks{};
  }

  bool pollEvent(BlePlatformEvent& outEvent) noexcept override {
    outEvent.clear();
    if (queue.empty()) return false;
    outEvent = queue.front();
    queue.erase(queue.begin());
    return true;
  }

  Error resetWifiStateOnFailure() noexcept override {
    ++resetFailureCalls;
    return Error::Ok;
  }

  Error resetProvisionedWifi() noexcept override {
    ++resetProvCalls;
    return Error::Ok;
  }

  bool releaseBtMemory() noexcept override {
    // Enforce stop+deinit before releasing BT memory, mirroring Esp32BleProvisioningPlatform.
    if (active) {
      return false;
    }
    ++releaseBtCalls;
    if (releaseBtResult) {
      btMemReleased = true;
      return true;
    }
    return false;
  }

  bool wasBtMemoryReleased() const noexcept override { return btMemReleased; }

  void log(LogLevel, const char* msg) noexcept override {
    if (msg != nullptr) {
      logs.emplace_back(msg);
    }
  }

  void pushWifiCredRecv(const char* ssid, const char* pass) {
    BlePlatformEvent ev{};
    ev.type = BlePlatformEventType::WifiCredRecv;
    std::snprintf(ev.wifiCreds.ssid, sizeof(ev.wifiCreds.ssid), "%s", ssid);
    std::snprintf(ev.wifiCreds.password, sizeof(ev.wifiCreds.password), "%s", pass);
    queue.push_back(ev);
  }

  void pushSimple(BlePlatformEventType t, bool released = false) {
    BlePlatformEvent ev{};
    ev.type = t;
    ev.btMemoryReleased = released;
    if (released) {
      btMemReleased = true;
    }
    queue.push_back(ev);
  }

  std::string invokeDeviceInfo(std::string_view req) {
    char buf[kMaxBleDeviceInfoRespBytes + 1]{};
    std::size_t len = 0U;
    if (hooks.onDeviceInfo != nullptr) {
      hooks.onDeviceInfo(req, buf, sizeof(buf), len, hooks.ctx);
    }
    return std::string(buf, len);
  }

  std::string invokeClaimContext(std::string_view req) {
    char buf[kMaxBleDeviceInfoRespBytes + 1]{};
    std::size_t len = 0U;
    bool accepted = false;
    BleClaimContext claim{};
    if (hooks.onClaimContext != nullptr) {
      hooks.onClaimContext(req, claim, accepted, buf, sizeof(buf), len, hooks.ctx);
    }
    if (accepted) {
      BlePlatformEvent ev{};
      ev.type = BlePlatformEventType::ClaimContextReceived;
      ev.claim = claim;
      queue.push_back(ev);
    }
    claim.clear();
    return std::string(buf, len);
  }
};

static constexpr const char* kTestValidPop = "TL-X8kP#9mR4vQ2z";
static constexpr const char* kTestAccessToken =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static constexpr const char* kTestProjectKey =
    "tlp1.demo_proj.AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

void testProvisioningLockAndMutex() {
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);
  EXPECT_FALSE(ThingsLinkProvisioningLock::tryAcquire(ProvisioningTransport::None));
  EXPECT_TRUE(ThingsLinkProvisioningLock::tryAcquire(ProvisioningTransport::SoftAp));
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::SoftAp);
  EXPECT_FALSE(ThingsLinkProvisioningLock::tryAcquire(ProvisioningTransport::Ble));
  // Wrong owner cannot release lock.
  ThingsLinkProvisioningLock::release(ProvisioningTransport::Ble);
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::SoftAp);
  ThingsLinkProvisioningLock::release(ProvisioningTransport::SoftAp);
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

  // SoftAP holding lock blocks BLE start() -> Error::Busy.
  MockSoftApPlatform apPlat;
  MockWifiStorage apStore;
  MockBlePlatform blePlat;
  MockWifiStorage bleStore;

  {
    ThingsLinkWiFiManager wm(&apPlat, &apStore);
    ThingsLinkBLEProvisioning ble(&blePlat, &bleStore);

    EXPECT_EQ(wm.startConfigPortal(), Error::Ok);
    EXPECT_EQ(apPlat.startApCalls, 1);
    EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::SoftAp);

    BleProvisioningConfig cfg{};
    cfg.pop = kTestValidPop;
    EXPECT_EQ(ble.start(cfg), Error::Busy);
    EXPECT_EQ(blePlat.startCalls, 0);
    EXPECT_FALSE(ble.isActive());

    wm.stopConfigPortal();
    EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

    // BLE acquires lock -> SoftAP startConfigPortal() returns Error::Busy.
    EXPECT_EQ(ble.start(cfg), Error::Ok);
    EXPECT_EQ(blePlat.startCalls, 1);
    EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::Ble);

    EXPECT_EQ(wm.startConfigPortal(), Error::Busy);
    EXPECT_EQ(apPlat.startApCalls, 1);
    EXPECT_FALSE(wm.isPortalActive());

    // Scope exit destructs ble while active -> must stop BLE platform & release lock cleanly!
  }
  EXPECT_EQ(blePlat.stopCalls, 1);
  EXPECT_FALSE(blePlat.active);
  EXPECT_EQ(blePlat.hooks.ctx, nullptr);
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

  // Verify ThingsLinkWiFiManager destructor also releases lock cleanly if left active.
  {
    ThingsLinkWiFiManager wm2(&apPlat, &apStore);
    EXPECT_EQ(wm2.startConfigPortal(), Error::Ok);
    EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::SoftAp);
  }
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);
}

void testPopUuidAndServiceNameValidation() {
  // Invalid PoP cases
  EXPECT_FALSE(validateBlePop(""));
  EXPECT_FALSE(validateBlePop("short7!"));
  EXPECT_FALSE(validateBlePop(std::string(65U, 'a')));
  EXPECT_FALSE(validateBlePop("ab cd1234!"));       // space
  EXPECT_FALSE(validateBlePop("valid\tpop123"));    // tab
  EXPECT_FALSE(validateBlePop("valid\npop123"));    // newline
  EXPECT_FALSE(validateBlePop("valid\x7fpop123"));  // DEL
  EXPECT_FALSE(validateBlePop("aaaaaaaa"));         // all identical
  EXPECT_FALSE(validateBlePop("!!!!!!!!!!!!"));     // all identical
  // Weak blacklist (case-insensitive)
  EXPECT_FALSE(validateBlePop("abcd1234"));
  EXPECT_FALSE(validateBlePop("ABCD1234"));
  EXPECT_FALSE(validateBlePop("12345678"));
  EXPECT_FALSE(validateBlePop("123456789"));
  EXPECT_FALSE(validateBlePop("00000000"));
  EXPECT_FALSE(validateBlePop("11111111"));
  EXPECT_FALSE(validateBlePop("PaSsWoRd"));
  EXPECT_FALSE(validateBlePop("ThingsLink"));
  EXPECT_FALSE(validateBlePop("ESP32POP"));

  // Valid PoPs (8..64 visible non-ws ASCII)
  EXPECT_TRUE(validateBlePop("Ab9#xZ1!"));
  EXPECT_TRUE(validateBlePop(kTestValidPop));
  std::string maxPop(63U, 'A');
  maxPop.push_back('9');
  EXPECT_TRUE(validateBlePop(maxPop));
  maxPop.push_back('Z');
  EXPECT_FALSE(validateBlePop(maxPop));

  // Service UUID validation & RFC 4122 big-endian -> BLE LSB-first conversion
  EXPECT_TRUE(isValidBleServiceUuid(kDefaultBleServiceUuid));
  std::uint8_t zeroUuid[16]{};
  EXPECT_FALSE(isValidBleServiceUuid(zeroUuid));
  EXPECT_FALSE(isValidBleServiceUuid(nullptr));
  std::uint8_t leUuid[16]{};
  bleUuidBigEndianToLittleEndian(kDefaultBleServiceUuid, leUuid);
  const std::uint8_t expectedLe[16] = {
      0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U, 0x21U, 0xa8U,
      0x3aU, 0x4bU, 0x4eU, 0x9cU, 0x01U, 0x00U, 0x6cU, 0x74U,
  };
  EXPECT_EQ(std::memcmp(leUuid, expectedLe, 16U), 0);
  std::uint8_t roundTrip[16]{};
  bleUuidBigEndianToLittleEndian(leUuid, roundTrip);
  EXPECT_EQ(std::memcmp(roundTrip, kDefaultBleServiceUuid, 16U), 0);

  // Service name building
  char nameBuf[32]{};
  EXPECT_EQ(buildBleServiceName("", "d4e5f6", nameBuf, sizeof(nameBuf)), Error::Ok);
  EXPECT_EQ(std::string_view(nameBuf), "TL_D4E5F6");

  EXPECT_EQ(buildBleServiceName("TL", "a1b2c3", nameBuf, sizeof(nameBuf)), Error::Ok);
  EXPECT_EQ(std::string_view(nameBuf), "TL_A1B2C3");

  EXPECT_EQ(buildBleServiceName("TL_", "a1b2c3", nameBuf, sizeof(nameBuf)), Error::Ok);
  EXPECT_EQ(std::string_view(nameBuf), "TL_A1B2C3");

  // Exact 16-byte limit: 9 + 1 + 6 = 16
  EXPECT_EQ(buildBleServiceName("MyDevice9", "010203", nameBuf, sizeof(nameBuf)), Error::Ok);
  EXPECT_EQ(std::string_view(nameBuf), "MyDevice9_010203");

  // 17 bytes -> TooLarge
  EXPECT_EQ(buildBleServiceName("MyDevice10", "010203", nameBuf, sizeof(nameBuf)), Error::TooLarge);
  // Invalid characters
  EXPECT_EQ(buildBleServiceName("Bad Name", "010203", nameBuf, sizeof(nameBuf)), Error::InvalidArgument);
  EXPECT_EQ(buildBleServiceName("Bad/Name", "010203", nameBuf, sizeof(nameBuf)), Error::InvalidArgument);
  EXPECT_EQ(buildBleServiceName("TL", "12345", nameBuf, sizeof(nameBuf)), Error::InvalidArgument);
  EXPECT_EQ(buildBleServiceName("TL", "GGGGGG", nameBuf, sizeof(nameBuf)), Error::InvalidArgument);
  // Buffer too small
  EXPECT_EQ(buildBleServiceName("TL", "010203", nameBuf, 9U), Error::BufferTooSmall);

  // Config-level rejections on ThingsLinkBLEProvisioning::start()
  MockBlePlatform plat;
  MockWifiStorage store;
  ThingsLinkBLEProvisioning ble(&plat, &store);

  EXPECT_EQ(ble.setServiceUuid(zeroUuid), Error::InvalidArgument);
  EXPECT_EQ(ble.setServiceUuid(nullptr), Error::InvalidArgument);

  BleProvisioningConfig cfg{};
  cfg.pop = kTestValidPop;
  cfg.security = BleSecurityMode::Security2;
  EXPECT_EQ(ble.start(cfg), Error::Unsupported);

  cfg.security = BleSecurityMode::Security1;
  cfg.pop = nullptr;
  EXPECT_EQ(ble.start(cfg), Error::InvalidCredentials);
  cfg.pop = "abcd1234";
  EXPECT_EQ(ble.start(cfg), Error::InvalidCredentials);

  cfg.pop = kTestValidPop;
  cfg.serviceNamePrefix = "WayTooLongPrefix";
  EXPECT_EQ(ble.start(cfg), Error::TooLarge);

  cfg.serviceNamePrefix = "Bad Prefix";
  EXPECT_EQ(ble.start(cfg), Error::InvalidArgument);

  plat.supported = false;
  cfg.serviceNamePrefix = "TL";
  EXPECT_EQ(ble.start(cfg), Error::Unsupported);
}

void testDeviceInfoEndpoint() {
  BleDeviceInfoView view{
      "esp32_a1b2c3d4e5f6",
      "D4E5F6",
      "esp32s3",
      "project_certificate",
  };
  char out[kMaxBleDeviceInfoRespBytes + 1]{};
  std::size_t outLen = 0U;

  // Empty and empty-object requests accepted
  EXPECT_TRUE(handleBleDeviceInfoRequest("", view, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen),
            "{\"profile_version\":\"1.0\",\"device_key\":\"esp32_a1b2c3d4e5f6\","
            "\"instance_id\":\"D4E5F6\",\"chip_family\":\"esp32s3\","
            "\"provisioning_mode\":\"project_certificate\"}");
  EXPECT_EQ(validateJson(std::string_view(out, outLen)), Error::Ok);

  EXPECT_TRUE(handleBleDeviceInfoRequest("  { \t\n } ", view, out, sizeof(out), outLen));
  EXPECT_TRUE(std::string_view(out, outLen).find("\"profile_version\":\"1.0\"") != std::string_view::npos);

  // Invalid requests rejected
  EXPECT_FALSE(handleBleDeviceInfoRequest("{\"extra\":1}", view, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_request\"}");

  EXPECT_FALSE(handleBleDeviceInfoRequest("[]", view, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_request\"}");

  std::string tooBig(65U, ' ');
  EXPECT_FALSE(handleBleDeviceInfoRequest(tooBig, view, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_request\"}");

  // Escaping safety check
  BleDeviceInfoView escView{"dev\"quote\\slash", "001122", "esp32c6", "direct_v2"};
  EXPECT_TRUE(handleBleDeviceInfoRequest("{}", escView, out, sizeof(out), outLen));
  EXPECT_EQ(validateJson(std::string_view(out, outLen)), Error::Ok);
  EXPECT_TRUE(std::string_view(out, outLen).find("dev\\\"quote\\\\slash") != std::string_view::npos);
}

void testClaimContextEndpoint() {
  BleClaimContext ctx{};
  char out[kMaxBleDeviceInfoRespBytes + 1]{};
  std::size_t outLen = 0U;

  // Negative cases
  EXPECT_FALSE(handleBleClaimContextRequest("", "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_json\"}");

  std::string oversized(513U, 'a');
  EXPECT_FALSE(handleBleClaimContextRequest(oversized, "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"payload_too_large\"}");

  EXPECT_FALSE(handleBleClaimContextRequest("{bad", "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_json\"}");

  EXPECT_FALSE(handleBleClaimContextRequest("[1,2,3]", "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_json\"}");

  // Duplicate keys (literal & \u-escaped) rejected by strict validateJson
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"schema_version\":\"1.0\",\"claim_token\":\"tok_abc12345\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_json\"}");

  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"claim_token\":\"tok_1\",\"\\u0063laim_token\":\"tok_2\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_json\"}");

  // Unknown field
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"claim_token\":\"tok_abc\",\"evil\":true}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"unknown_field\"}");
  EXPECT_EQ(ctx.claimToken[0], '\0');

  // Null field
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"claim_token\":null,\"binding_nonce\":\"0123456789abcdef\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  // Unsupported version
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"2.0\",\"claim_token\":\"tok_abc12345\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"unsupported_version\"}");

  // Missing schema_version
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"claim_token\":\"tok_abc12345\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  // Missing both claim_token & binding_nonce
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"project_code\":\"demo_proj\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"missing_claim_fields\"}");

  // Invalid claim_token (whitespace / control)
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"claim_token\":\"has space\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  // Invalid binding_nonce (short / non-hex)
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"binding_nonce\":\"0123456789abcde\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"binding_nonce\":\"0123456789abcdeg\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  // Invalid expires_at_ms (negative, float, scientific, string)
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"binding_nonce\":\"0123456789abcdef\",\"expires_at_ms\":-1}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"binding_nonce\":\"0123456789abcdef\",\"expires_at_ms\":12.5}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"binding_nonce\":\"0123456789abcdef\",\"expires_at_ms\":1e6}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"binding_nonce\":\"0123456789abcdef\",\"expires_at_ms\":\"123\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"invalid_field\"}");

  // Project mismatch anti-hijack
  EXPECT_FALSE(handleBleClaimContextRequest(
      "{\"schema_version\":\"1.0\",\"claim_token\":\"SECRET_CLAIM_XYZ\",\"project_code\":\"evil_proj\"}",
      "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen), "{\"ok\":false,\"error\":\"project_mismatch\"}");
  EXPECT_EQ(ctx.claimToken[0], '\0');

  // Valid full payload -> accepted, zero echo of claim_token!
  const char* secretClaim = "CLAIM_SECRET_998877665544332211";
  std::string validJson =
      std::string("{\"schema_version\":\"1.0\",\"claim_token\":\"") + secretClaim +
      "\",\"project_code\":\"demo_proj\",\"binding_nonce\":\"0123456789abcdefABCDEF01\","
      "\"expires_at_ms\":1760000000000}";
  EXPECT_TRUE(handleBleClaimContextRequest(validJson, "demo_proj", ctx, out, sizeof(out), outLen));
  EXPECT_EQ(std::string_view(out, outLen),
            "{\"ok\":true,\"schema_version\":\"1.0\",\"accepted\":true}");
  EXPECT_TRUE(std::string_view(out, outLen).find(secretClaim) == std::string_view::npos);
  EXPECT_EQ(std::string_view(ctx.schemaVersion), "1.0");
  EXPECT_EQ(std::string_view(ctx.claimToken), secretClaim);
  EXPECT_EQ(std::string_view(ctx.projectCode), "demo_proj");
  EXPECT_EQ(std::string_view(ctx.bindingNonce), "0123456789abcdefABCDEF01");
  EXPECT_TRUE(ctx.hasExpiresAtMs);
  EXPECT_EQ(ctx.expiresAtMs, 1760000000000ULL);

  ctx.clear();
  EXPECT_EQ(ctx.claimToken[0], '\0');
  EXPECT_FALSE(ctx.hasExpiresAtMs);
}

void testStateMachineStorageRetryTimeoutAndMemoryPolicies() {
  MockBlePlatform plat;
  MockWifiStorage store;

  // Pre-seed a known-good TLWF credential to prove CRED_FAIL does not corrupt it.
  StoredWifiCredentials oldWifi{};
  std::snprintf(oldWifi.ssid, sizeof(oldWifi.ssid), "OldGoodAp");
  std::snprintf(oldWifi.password, sizeof(oldWifi.password), "OldGoodPass123");
  EXPECT_EQ(ThingsLinkWifiStorage::save(store, oldWifi), Error::Ok);
  oldWifi.clear();

  ThingsLinkMQTT mqtt("mqtt.example.thingslink.io", kTestAccessToken, kTestProjectKey, "esp32_ble_01");
  ThingsLinkBLEProvisioning ble(&plat, &store);
  ble.linkMQTTClient(&mqtt);
  ble.enableDebuggingMessages(true);

  std::vector<BleProvisioningState> states;
  std::string cbClaimToken;
  std::string cbWifiSsid;
  int errorCount = 0;

  ble.onStateChanged(
      [](BleProvisioningState st, void* c) {
        static_cast<std::vector<BleProvisioningState>*>(c)->push_back(st);
      },
      &states);
  ble.onClaimContext(
      [](const BleClaimContext& cl, void* c) {
        *static_cast<std::string*>(c) = cl.claimToken;
      },
      &cbClaimToken);
  ble.onWifiProvisioned(
      [](std::string_view ssid, void* c) {
        *static_cast<std::string*>(c) = std::string(ssid);
      },
      &cbWifiSsid);
  ble.onError([](Error, const char*, void* c) { ++(*static_cast<int*>(c)); }, &errorCount);

  BleProvisioningConfig cfg{};
  cfg.pop = kTestValidPop;
  cfg.serviceNamePrefix = "TL";
  cfg.timeoutSec = 30U;
  cfg.memoryPolicy = BleMemoryPolicy::KeepReusable;

  EXPECT_EQ(ble.start(cfg), Error::Ok);
  EXPECT_EQ(ble.state(), BleProvisioningState::Advertising);
  EXPECT_EQ(ble.getServiceName(), "TL_D4E5F6");
  EXPECT_EQ(ble.getInstanceId(), "D4E5F6");

  // 1. Query tc-device-info via live endpoint hook -> strict 5-field JSON, zero secrets!
  const std::string devInfoResp = plat.invokeDeviceInfo("{}");
  EXPECT_EQ(devInfoResp,
            "{\"profile_version\":\"1.0\",\"device_key\":\"esp32_ble_01\","
            "\"instance_id\":\"D4E5F6\",\"chip_family\":\"esp32s3\","
            "\"provisioning_mode\":\"direct_v2\"}");

  // 2. Write tc-claim-context (wrong project rejected, matching project accepted + delivered via process())
  const std::string badClaimResp = plat.invokeClaimContext(
      "{\"schema_version\":\"1.0\",\"claim_token\":\"BAD_TOK_12345678\",\"project_code\":\"other_proj\"}");
  EXPECT_EQ(badClaimResp, "{\"ok\":false,\"error\":\"project_mismatch\"}");

  const char* liveClaimSecret = "LIVE_CLAIM_SECRET_AABBCCDD";
  const std::string goodClaimResp = plat.invokeClaimContext(
      std::string("{\"schema_version\":\"1.0\",\"claim_token\":\"") + liveClaimSecret +
      "\",\"project_code\":\"demo_proj\",\"binding_nonce\":\"aabbccddeeff0011\"}");
  EXPECT_EQ(goodClaimResp, "{\"ok\":true,\"schema_version\":\"1.0\",\"accepted\":true}");
  EXPECT_TRUE(cbClaimToken.empty());  // Not invoked on BLE thread; awaits process()!
  ble.process();
  EXPECT_EQ(cbClaimToken, liveClaimSecret);

  // 3. CRED_RECV -> CRED_FAIL: must NOT overwrite OldGoodAp and must invoke resetWifiStateOnFailure()
  const char* badWifiPass = "WrongWifiPassword!99";
  plat.pushWifiCredRecv("WrongAp", badWifiPass);
  plat.pushSimple(BlePlatformEventType::WifiCredFail);
  ble.process();
  EXPECT_EQ(ble.state(), BleProvisioningState::Failed);
  EXPECT_EQ(plat.resetFailureCalls, 1);
  EXPECT_EQ(errorCount, 1);

  StoredWifiCredentials verifyOld{};
  EXPECT_EQ(ThingsLinkWifiStorage::load(store, verifyOld), StorageReadStatus::Found);
  EXPECT_EQ(std::string_view(verifyOld.ssid), "OldGoodAp");
  verifyOld.clear();

  // 4. Retry in same session: CRED_RECV -> CRED_SUCCESS -> Ended -> TLWF persisted & lock released!
  const char* goodWifiPass = "SuperSecretWifiPass!42";
  plat.pushWifiCredRecv("NewOfficeWifi", goodWifiPass);
  plat.pushSimple(BlePlatformEventType::WifiCredSuccess);
  plat.pushSimple(BlePlatformEventType::Ended, false);
  ble.process();
  EXPECT_EQ(ble.state(), BleProvisioningState::Provisioned);
  EXPECT_FALSE(ble.isActive());
  EXPECT_EQ(cbWifiSsid, "NewOfficeWifi");
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

  StoredWifiCredentials verifyNew{};
  EXPECT_EQ(ThingsLinkWifiStorage::load(store, verifyNew), StorageReadStatus::Found);
  EXPECT_EQ(std::string_view(verifyNew.ssid), "NewOfficeWifi");
  EXPECT_EQ(std::string_view(verifyNew.password), goodWifiPass);
  verifyNew.clear();

  // 5. KeepReusable allows 2nd start() + verify timeout stops BLE & releases lock
  EXPECT_FALSE(ble.isBtMemoryReleased());
  EXPECT_EQ(ble.start(cfg), Error::Ok);
  EXPECT_EQ(ble.state(), BleProvisioningState::Advertising);
  plat.nowMs += 29999ULL;
  ble.process();
  EXPECT_TRUE(ble.isActive());
  plat.nowMs += 1ULL;
  ble.process();
  EXPECT_FALSE(ble.isActive());
  EXPECT_EQ(ble.state(), BleProvisioningState::Stopped);
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

  // 6. timeoutSec = 0 never times out
  cfg.timeoutSec = 0U;
  EXPECT_EQ(ble.start(cfg), Error::Ok);
  plat.nowMs += 36000000ULL;
  ble.process();
  EXPECT_TRUE(ble.isActive());
  ble.stop();
  EXPECT_FALSE(ble.isActive());

  // 7. resetProvisionedCredentials clears TLWF + calls platform reset
  EXPECT_EQ(ble.resetProvisionedCredentials(), Error::Ok);
  EXPECT_EQ(plat.resetProvCalls, 1);
  StoredWifiCredentials verifyCleared{};
  EXPECT_EQ(ThingsLinkWifiStorage::load(store, verifyCleared), StorageReadStatus::NotFound);

  // 8. ReleaseBtMemoryOnSuccess: after success + Ended, finishSessionCleanup() explicitly
  //    invokes releaseBtMemory(), and 2nd start() returns Error::Unsupported!
  cfg.timeoutSec = 60U;
  cfg.memoryPolicy = BleMemoryPolicy::ReleaseBtMemoryOnSuccess;
  EXPECT_EQ(ble.start(cfg), Error::Ok);
  plat.pushWifiCredRecv("FinalWifi", goodWifiPass);
  plat.pushSimple(BlePlatformEventType::WifiCredSuccess);
  plat.pushSimple(BlePlatformEventType::Ended);
  ble.process();
  EXPECT_EQ(ble.state(), BleProvisioningState::Provisioned);
  EXPECT_EQ(plat.releaseBtCalls, 1);
  EXPECT_TRUE(ble.isBtMemoryReleased());
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);
  EXPECT_EQ(ble.start(cfg), Error::Unsupported);
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

  // 9. Zero-secret log audit across ALL emitted SDK logs
  const char* forbiddenSecrets[] = {
      kTestValidPop,
      liveClaimSecret,
      badWifiPass,
      goodWifiPass,
      kTestAccessToken,
      kTestProjectKey,
      "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
  };
  EXPECT_TRUE(!plat.logs.empty());
  for (const std::string& line : plat.logs) {
    for (const char* sec : forbiddenSecrets) {
      EXPECT_TRUE(line.find(sec) == std::string::npos);
    }
  }
}

void testReleaseBtPolicyDestructorAndStorageFailure() {
  MockBlePlatform plat;
  MockWifiStorage store;

  int wifiProvCount = 0;
  std::string lastWifiSsid;
  int errorCount = 0;
  Error lastErrCb = Error::Ok;
  std::string lastErrDetail;

  ThingsLinkBLEProvisioning ble(&plat, &store);

  struct CbCtx {
    int* wifiCount;
    std::string* wifiSsid;
    int* errCount;
    Error* errCode;
    std::string* errDetail;
  } cbCtx{&wifiProvCount, &lastWifiSsid, &errorCount, &lastErrCb, &lastErrDetail};

  ble.onWifiProvisioned(
      [](std::string_view ssid, void* c) {
        auto* ctx = static_cast<CbCtx*>(c);
        ++(*ctx->wifiCount);
        *ctx->wifiSsid = std::string(ssid);
      },
      &cbCtx);
  ble.onError(
      [](Error err, const char* detail, void* c) {
        auto* ctx = static_cast<CbCtx*>(c);
        ++(*ctx->errCount);
        *ctx->errCode = err;
        *ctx->errDetail = (detail != nullptr) ? detail : "";
      },
      &cbCtx);

  BleProvisioningConfig cfg{};
  cfg.pop = kTestValidPop;
  cfg.serviceNamePrefix = "TL";
  cfg.timeoutSec = 30U;
  cfg.memoryPolicy = BleMemoryPolicy::ReleaseBtMemoryOnSuccess;

  // 1. Timeout under ReleaseBtMemoryOnSuccess must NOT release BT memory and must allow restart.
  EXPECT_EQ(ble.start(cfg), Error::Ok);
  plat.nowMs += 30000ULL;
  ble.process();
  EXPECT_EQ(ble.state(), BleProvisioningState::Stopped);
  EXPECT_FALSE(ble.isActive());
  EXPECT_EQ(plat.stopCalls, 1);
  EXPECT_EQ(plat.releaseBtCalls, 0);
  EXPECT_FALSE(ble.isBtMemoryReleased());
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

  // 2. Manual stop() while Advertising under ReleaseBtMemoryOnSuccess must NOT release BT memory.
  EXPECT_EQ(ble.start(cfg), Error::Ok);
  EXPECT_EQ(plat.startCalls, 2);
  ble.stop();
  EXPECT_EQ(ble.state(), BleProvisioningState::Stopped);
  EXPECT_FALSE(ble.isActive());
  EXPECT_EQ(plat.stopCalls, 2);
  EXPECT_EQ(plat.releaseBtCalls, 0);
  EXPECT_FALSE(ble.isBtMemoryReleased());
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

  // 3. WifiCredFail + Ended under ReleaseBtMemoryOnSuccess must NOT release BT memory.
  EXPECT_EQ(ble.start(cfg), Error::Ok);
  plat.pushWifiCredRecv("BadCredAp", "WrongPass!123");
  plat.pushSimple(BlePlatformEventType::WifiCredFail);
  plat.pushSimple(BlePlatformEventType::Ended);
  ble.process();
  EXPECT_EQ(ble.state(), BleProvisioningState::Stopped);
  EXPECT_EQ(plat.releaseBtCalls, 0);
  EXPECT_FALSE(ble.isBtMemoryReleased());
  EXPECT_EQ(wifiProvCount, 0);

  // 4. TLWF storage save() failure on WifiCredSuccess -> Failed, no wifiProvCb, no BT release!
  EXPECT_EQ(ble.start(cfg), Error::Ok);
  store.failNextSave = true;
  plat.pushWifiCredRecv("StorageFailAp", "ValidWifiPass!77");
  plat.pushSimple(BlePlatformEventType::WifiCredSuccess);
  ble.process();
  EXPECT_EQ(ble.state(), BleProvisioningState::Failed);
  EXPECT_EQ(ble.getLastError(), Error::StorageFailed);
  EXPECT_EQ(lastErrCb, Error::StorageFailed);
  EXPECT_EQ(lastErrDetail, "ble_wifi_storage_save_failed");
  EXPECT_EQ(wifiProvCount, 0);
  EXPECT_EQ(plat.releaseBtCalls, 0);
  EXPECT_FALSE(ble.isBtMemoryReleased());

  // Subsequent Ended after storage failure still must NOT release BT memory and must allow restart.
  plat.pushSimple(BlePlatformEventType::Ended);
  ble.process();
  EXPECT_EQ(ble.state(), BleProvisioningState::Stopped);
  EXPECT_FALSE(ble.isActive());
  EXPECT_EQ(plat.releaseBtCalls, 0);
  EXPECT_FALSE(ble.isBtMemoryReleased());
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);

  // 5. True Provisioned + Ended under ReleaseBtMemoryOnSuccess releases BT memory ONCE,
  //    after stopBleProvisioning(), and blocks subsequent start() with Error::Unsupported.
  EXPECT_EQ(ble.start(cfg), Error::Ok);
  plat.pushWifiCredRecv("PersistedAp", "ValidWifiPass!88");
  plat.pushSimple(BlePlatformEventType::WifiCredSuccess);
  plat.pushSimple(BlePlatformEventType::Ended);
  ble.process();
  EXPECT_EQ(ble.state(), BleProvisioningState::Provisioned);
  EXPECT_FALSE(ble.isActive());
  EXPECT_EQ(wifiProvCount, 1);
  EXPECT_EQ(lastWifiSsid, "PersistedAp");
  EXPECT_EQ(plat.releaseBtCalls, 1);
  EXPECT_TRUE(ble.isBtMemoryReleased());
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);
  EXPECT_EQ(ble.start(cfg), Error::Unsupported);
  EXPECT_EQ(plat.releaseBtCalls, 1);

  // 6. Active instance leaving scope must call stop() -> stopBleProvisioning() first,
  //    clear endpoint hooks, NOT release BT memory, and release provisioning lock.
  MockBlePlatform dtorPlat;
  MockWifiStorage dtorStore;
  {
    ThingsLinkBLEProvisioning scopedBle(&dtorPlat, &dtorStore);
    EXPECT_EQ(scopedBle.start(cfg), Error::Ok);
    EXPECT_TRUE(dtorPlat.active);
    EXPECT_TRUE(dtorPlat.hooks.ctx != nullptr);
    EXPECT_EQ(dtorPlat.stopCalls, 0);
    EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::Ble);
  }
  EXPECT_EQ(dtorPlat.stopCalls, 1);
  EXPECT_FALSE(dtorPlat.active);
  EXPECT_EQ(dtorPlat.hooks.ctx, nullptr);
  EXPECT_EQ(dtorPlat.releaseBtCalls, 0);
  EXPECT_FALSE(dtorPlat.btMemReleased);
  EXPECT_EQ(ThingsLinkProvisioningLock::currentOwner(), ProvisioningTransport::None);
}

}  // namespace

int main() {
  testProvisioningLockAndMutex();
  testPopUuidAndServiceNameValidation();
  testDeviceInfoEndpoint();
  testClaimContextEndpoint();
  testStateMachineStorageRetryTimeoutAndMemoryPolicies();
  testReleaseBtPolicyDestructorAndStorageFailure();
  std::printf("[SUITE] test_ble_provisioning: passed=%d failed=%d\n", gPassed, gFailed);
  return (gFailed == 0) ? 0 : 1;
}
