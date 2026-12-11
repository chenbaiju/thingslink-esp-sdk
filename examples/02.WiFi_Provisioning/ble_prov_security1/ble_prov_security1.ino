/*
 * ThingsLink ESP SDK - BLE Wi-Fi Provisioning (protocomm Security 1)
 *
 * Partition & Hardware Note:
 *   - On BLE-capable 4MB ESP32 modules (esp32, esp32s3, esp32c3, esp32c6), select
 *     PartitionScheme=min_spiffs (1.9 MB APP) or an 8MB partition table when compiling.
 *   - On chips without BLE hardware (esp32s2, esp8266), this sketch compiles cleanly
 *     and prints a runtime notice via THINGSLINK_HAS_BLE_PROVISIONING == 0.
 *
 * Security Warning:
 *   - Replace kBlePop with a unique high-entropy per-device Proof-of-Possession secret
 *     (e.g., factory-flashed QR/label code, 8..64 visible ASCII chars).
 *   - NEVER use weak/default PoPs (e.g. "abcd1234", "12345678") in production, and NEVER
 *     log PoP, claim_token, Wi-Fi password, or MQTT secrets to Serial.
 *
 * Provisioning Client Sequence (Security 1):
 *   1. Establish protocomm Security 1 session (X25519 + PoP + AES-CTR) using service UUID
 *      746c0001-9c4e-4b3a-a821-010000000001.
 *   2. Read encrypted custom endpoint "tc-device-info" and write "tc-claim-context" FIRST.
 *   3. Send Wi-Fi credentials on standard "prov-config" (auto-stops GATT on STA success).
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdio>

using namespace thingslink::esp;

#if THINGSLINK_HAS_BLE_PROVISIONING

// Replace with your production broker, credentials, and unique per-device PoP.
static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_ble_demo_001";

// Example non-weak placeholder PoP (MUST be replaced per device in production).
static constexpr const char* kBlePop = "TL-Q9xK#4mV7pR2n";
static constexpr int kResetButtonPin = 0;  // BOOT button on most ESP32 devkits (active LOW)
static constexpr unsigned long kLongPressResetMs = 3000UL;

static ThingsLinkMQTT mqttClient(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static ThingsLinkBLEProvisioning bleProv;
static Esp32NvsWifiStorage wifiStorage;

static bool gButtonHeld = false;
static bool gLongPressHandled = false;
static unsigned long gButtonPressStartMs = 0UL;
static bool gMqttStarted = false;

static const char* bleStateName(BleProvisioningState st) noexcept {
  switch (st) {
    case BleProvisioningState::Idle: return "Idle";
    case BleProvisioningState::Advertising: return "Advertising";
    case BleProvisioningState::ConnectingWifi: return "ConnectingWifi";
    case BleProvisioningState::Provisioned: return "Provisioned";
    case BleProvisioningState::Failed: return "Failed";
    case BleProvisioningState::Stopped: return "Stopped";
  }
  return "Unknown";
}

static void startBleSession() {
  BleProvisioningConfig cfg{};
  cfg.pop = kBlePop;
  cfg.serviceNamePrefix = "TL";
  cfg.timeoutSec = 180U;
  cfg.security = BleSecurityMode::Security1;
  // Default KeepReusable allows restarting BLE via 3 s long-press without rebooting.
  // For tight-RAM apps that never re-enter BLE until reboot, set:
  // cfg.memoryPolicy = BleMemoryPolicy::ReleaseBtMemoryOnSuccess;
  cfg.memoryPolicy = BleMemoryPolicy::KeepReusable;

  const Error err = bleProv.start(cfg);
  if (err == Error::Ok) {
    Serial.printf("[ThingsLink] BLE Security 1 advertising as %.*s\n",
                  static_cast<int>(bleProv.getServiceName().size()),
                  bleProv.getServiceName().data());
  } else {
    Serial.printf("[ThingsLink] BLE start failed err=%u\n", static_cast<unsigned>(err));
  }
}

static void onBleStateChanged(BleProvisioningState state, void*) {
  Serial.printf("[ThingsLink] BLE state -> %s\n", bleStateName(state));
}

static void onBleClaimContext(const BleClaimContext& claim, void*) {
  // Print ONLY public claim metadata; NEVER print claim.claimToken!
  Serial.printf("[ThingsLink] Claim context accepted schema=%s project=%s nonce=%s\n",
                claim.schemaVersion,
                claim.projectCode,
                claim.bindingNonce);
}

static void onBleWifiProvisioned(std::string_view ssid, void*) {
  Serial.printf("[ThingsLink] Wi-Fi provisioned via BLE ssid=%.*s\n",
                static_cast<int>(ssid.size()), ssid.data());
  gMqttStarted = true;
}

static void onBleError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] BLE error=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

static void onMqttReady(void*) {
  Serial.println("[ThingsLink] MQTTS Ready over BLE-provisioned Wi-Fi");
}

static void pollResetButton(unsigned long nowMs) {
  const bool pressed = (digitalRead(kResetButtonPin) == LOW);
  if (pressed) {
    if (!gButtonHeld) {
      gButtonHeld = true;
      gLongPressHandled = false;
      gButtonPressStartMs = nowMs;
    } else if (!gLongPressHandled && (nowMs - gButtonPressStartMs) >= kLongPressResetMs) {
      gLongPressHandled = true;
      Serial.println("[ThingsLink] 3 s long-press detected: clearing Wi-Fi & restarting BLE");
      mqttClient.disconnect();
      gMqttStarted = false;
      bleProv.stop();
      (void)bleProv.resetProvisionedCredentials();
      startBleSession();
    }
  } else {
    gButtonHeld = false;
    gLongPressHandled = false;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(kResetButtonPin, INPUT_PULLUP);
  Serial.println("\n[ThingsLink] Booting ESP32 BLE Security 1 provisioning example");

  mqttClient.setExternalWiFiManagement(true);
  mqttClient.enableDebuggingMessages(true);
  mqttClient.onReady(onMqttReady);

  bleProv.linkMQTTClient(&mqttClient);
  bleProv.enableDebuggingMessages(true);
  bleProv.onStateChanged(onBleStateChanged);
  bleProv.onClaimContext(onBleClaimContext);
  bleProv.onWifiProvisioned(onBleWifiProvisioned);
  bleProv.onError(onBleError);

  StoredWifiCredentials saved{};
  if (ThingsLinkWifiStorage::load(wifiStorage, saved) == StorageReadStatus::Found) {
    Serial.printf("[ThingsLink] Loaded saved TLWF Wi-Fi ssid=%s\n", saved.ssid);
    WiFi.mode(WIFI_STA);
    WiFi.begin(saved.ssid, (saved.password[0] != '\0') ? saved.password : nullptr);
    saved.clear();
    gMqttStarted = true;
  } else {
    saved.clear();
    startBleSession();
  }
}

void loop() {
  pollResetButton(millis());
  bleProv.process();
  if (gMqttStarted) {
    mqttClient.loop();
  }
}

#else

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] BLE provisioning is not supported on this chip (THINGSLINK_HAS_BLE_PROVISIONING == 0).");
  Serial.println("[ThingsLink] Use examples/02.WiFi_Provisioning/softap_web_and_api instead.");
}

void loop() {
  yield();
}

#endif
