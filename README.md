# ThingsLink ESP SDK (`ThingsLink_ESP_SDK`)

English | [简体中文](README_zh.md)

[![License](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![Platforms](https://img.shields.io/badge/Platforms-ESP32%20%7C%20ESP8266-green.svg)](#supported-hardware--partition-tables)
[![Standard](https://img.shields.io/badge/C%2B%2B-C%2B%2B17%20(-fno--exceptions%20-fno--rtti)-orange.svg)](#highlights)

Lightweight, zero-dependency IoT device SDK for **ESP32** and **ESP8266** connecting to the **ThingsLink** IoT platform over fail-closed MQTTS / HTTPS.

---

## Highlights

- **Zero Mandatory Third-Party Dependencies**: Compiles out of the box with only the official Arduino-ESP32 or Arduino-ESP8266 core (`ArduinoJson` is optionally detected via `__has_include(<ArduinoJson.h>)` when installed).
- **Pure C++17 Protocol Kernel**: Built with `-fno-exceptions -fno-rtti` and bounded stack frames (`<= 1024 B` under `-Os`), zero unbounded dynamic JSON allocations, strict schema validation, and request deduplication.
- **Fail-Closed TLS by Default**: MQTTS (`:8883`), optional MQTT over WSS (`:443 /mqtt` on ESP32), and HTTPS provisioning enforce TLS 1.2+ certificate chain and hostname verification out of the box; custom/self-hosted root CAs are supported via `setCACert()`.
- **Non-Blocking State Machine**: Single `client.loop()` drives Wi-Fi retry backoff, MQTTS connection, core topic subscription, authenticated monotonic UTC time synchronization, delayed tasks, and credential rotation self-healing without blocking your sketch.
- **Dual-Platform Support**: Unified API across **ESP32** (ESP32, S2, S3, C3, C6) and **ESP8266 / ESP8285**.
- **Built-in Wi-Fi Provisioning**: Non-blocking **SoftAP Captive Portal + JSON API** (both platforms) and **ESP32 BLE `protocomm Security 1`** (X25519 + PoP + AES-256-CTR) with hardware mutual-exclusion lock (`ThingsLinkProvisioningLock`).

---

## Supported Hardware & Partition Tables

| Family | Supported Chips / Boards | Core / Framework | BLE Security 1 | Recommended Flash / Partition |
| --- | --- | --- | --- | --- |
| **ESP32** | ESP32, ESP32-S3, ESP32-C3, ESP32-C6 | Arduino-ESP32 2.x (IDF 4.4) / 3.x (IDF 5.x) | Supported | Default 4MB for non-BLE; **`min_spiffs`** (1.9 MB APP) or 8MB+ for BLE examples |
| **ESP32-S2** | ESP32-S2 | Arduino-ESP32 2.x / 3.x | Compile-time fallback (`THINGSLINK_HAS_BLE_PROVISIONING == 0`) | Default 4MB |
| **ESP8266** | NodeMCU v2 (ESP-12E/F), ESP8285 | Arduino-ESP8266 3.x (BearSSL + LittleFS) | Compile-time fallback (`THINGSLINK_HAS_BLE_PROVISIONING == 0`) | 4MB (`1MB`+ FS) or 1MB (ESP8285) |

### Typical Footprint Reference

| Target Profile | Flash (Program Storage) | Global RAM | Notes |
| --- | --- | --- | --- |
| ESP32 / S3 / C3 / C6 (Non-BLE examples) | ~0.95 – 1.25 MB | ~50 – 100 KB | Fits in default 4MB (1.3 MB APP) partition |
| ESP32 / S3 / C3 / C6 (BLE `Security 1` example) | ~1.37 – 1.89 MB | ~95 – 118 KB | NimBLE ~1.37–1.66 MB (S3/C3/C6); Bluedroid ~1.89 MB (ESP32); use `PartitionScheme=min_spiffs` (1.9 MB APP) on 4MB+ flash |
| ESP8266 / ESP8285 (BearSSL + SoftAP) | ~420 – 480 KB | ~50 – 60 KB | Uses compact defaults (`THINGSLINK_MAX_JSON_BYTES=2048`) |

---

## Installation

No external libraries are required. Installing `ArduinoJson` is completely optional and only unlocks helper interoperability if your application already uses it.

### Arduino IDE

Install directly from GitHub today:

1. **ZIP Import**: Download the repository archive from <https://github.com/chenbaiju/thingslink-esp-sdk> (**Code -> Download ZIP**), then open **Sketch -> Include Library -> Add .ZIP Library...** in Arduino IDE.
2. **Git Clone**: Clone directly into your Arduino `libraries` folder:
   ```bash
   git clone https://github.com/chenbaiju/thingslink-esp-sdk.git ~/Documents/Arduino/libraries/ThingsLink_ESP_SDK
   ```
   *(Once indexed by the Arduino Library Manager, searching for `ThingsLink_ESP_SDK` will also be supported.)*
3. Select your ESP32 or ESP8266 board under **Tools -> Board**.
4. If compiling `ble_prov_security1` on a 4MB ESP32 module, select **Tools -> Partition Scheme -> Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)**.

### PlatformIO

Add the GitHub repository URL directly to `platformio.ini` (no extra `lib_deps` needed):

```ini
[env:esp32s3]
platform = espressif32
board = esp32-s3-devkitc-1
framework = arduino
board_build.partitions = min_spiffs.csv
lib_deps =
  https://github.com/chenbaiju/thingslink-esp-sdk.git#v0.1.0
```

For ESP8266:

```ini
[env:nodemcuv2]
platform = espressif8266
board = nodemcuv2
framework = arduino
board_build.filesystem = littlefs
lib_deps =
  https://github.com/chenbaiju/thingslink-esp-sdk.git#v0.1.0
```

---

## 5-Minute Quick Start

Include `<ThingsLink.h>` and pick the provisioning mode that matches your deployment:

### Mode 1: Direct v2 Device Credentials (One-Device-One-Secret)

```cpp
#include <Arduino.h>
#include <ThingsLink.h>

using namespace thingslink::esp;

static ThingsLinkMQTT client(
    "mqtt.example.thingslink.io",
    "YOUR_64_CHAR_LOWERCASE_HEX_ACCESS_TOKEN",
    "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET",
    "esp32_demo_001");

static unsigned long gLastReportMs = 0;

void setup() {
  Serial.begin(115200);
  // Optional: pass custom root CA PEM for self-hosted deployments:
  // client.setCACert(kRootCaPem);
  client.setWifiCredentials("YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD");
  client.onReady([](void*) {
    Serial.println("[ThingsLink] Connected & UTC synced");
  });
}

void loop() {
  client.loop();
  if (client.isReady() && millis() - gLastReportMs >= 10000UL) {
    gLastReportMs = millis();
    client.reportProperty("{\"temperature\":24.5,\"humidity\":52}");
  }
}
```

### Mode 2: Dynamic Project Certificate Provisioning (`withProjectCertificate`)

Ideal for fleet rollouts where each board auto-derives a stable hardware identity (`esp32_<EFUSE_MAC>`) or supplies a custom `deviceKey`, fetches its credential once via `POST /device/v1/certificate`, persists it atomically, and self-heals on credential rotation:

```cpp
#include <Arduino.h>
#include <ThingsLink.h>

using namespace thingslink::esp;

static ThingsLinkMQTT client = ThingsLinkMQTT::withProjectCertificate(
    "mqtt.example.thingslink.io",
    "https://api.example.thingslink.io",
    "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET",
    "",   // empty -> auto-derive "esp32_<12-HEX-MAC>"
    "",   // optional typeKey (mutually exclusive with productIdentifier)
    "");  // optional productIdentifier

void setup() {
  Serial.begin(115200);
  client.setWifiCredentials("YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD");
}

void loop() {
  client.loop();
}
```

### Mode 3: Product Secret Registration (`withProductSecret`, One-Type-One-Secret)

Registers once over HTTPS (`POST /api/v1/emqx/register` or `/register-by-product-identifier`), atomically stores the one-time credential with byte-for-byte read-back verification, and restores it on warm boots with zero HTTP calls:

```cpp
#include <Arduino.h>
#include <ThingsLink.h>

using namespace thingslink::esp;

static ThingsLinkMQTT client = ThingsLinkMQTT::withProductSecret(
    "mqtt.example.thingslink.io",
    "https://api.example.thingslink.io",
    "your_project",
    "YOUR_PRODUCT_KEY",
    "YOUR_PRODUCT_SECRET_AT_LEAST_32_CHARS",
    /*useProductIdentifier=*/false,
    /*deviceKey=*/"");

void setup() {
  Serial.begin(115200);
  client.setWifiCredentials("YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD");
}

void loop() {
  client.loop();
}
```

### Optional: MQTT over WSS (`:443 /mqtt`, ESP32 Only)

In restricted corporate or campus networks where outbound TCP `:8883` is blocked, ESP32 targets can opt into fail-closed MQTT over WSS on top of any authentication mode (v2, Legacy, Project Certificate, or Product Secret):

```cpp
// Parses wss://host[:port][/path] (defaults to port 443 and path "/mqtt"),
// enforces TLS 1.2+ (never downgrades to plaintext ws://).
const Error err = client.configureMqttWssEndpoint("wss://mqtt.example.thingslink.io/mqtt");
// Or switch transport mode explicitly:
// client.setTransportMode(TransportMode::MqttWss, "/mqtt");
```

> **Platform Boundary**: MQTT over WSS is supported on all **ESP32** chips (`ESP32`, `S2`, `S3`, `C3`, `C6`). On **ESP8266 / ESP8285**, `configureMqttWssEndpoint()`, `setTransportMode(TransportMode::MqttWss, ...)`, and `StreamMqttTransport::connect()` fail closed by returning `Error::Unsupported` (never silently downgrading to TCP/TLS or plaintext `ws://`).

---

## Wi-Fi Provisioning Guide

### 1. SoftAP Captive Portal + JSON API (`ThingsLinkWiFiManager`)

Works on both **ESP32** and **ESP8266** with zero blocking calls:

- **Captive Portal & 6 JSON Endpoints**:
  - `GET /api/info` (20 public device/network status fields, zero secrets)
  - `GET /api/provisioning`
  - `GET /api/wifilist`
  - `POST /api/wifisave`
  - `GET /api/wifistatus` (3-second grace window before stopping SoftAP so clients reliably read the connected result)
  - `POST /api/reset`
- **Anti-Accidental-AP Protection (10-Minute Router Outage Guard)**: Once Wi-Fi credentials are saved in persistent storage, temporary router outages retry in the background via `ThingsLinkWiFiRetry` exponential backoff and **never** silently reopen an open configuration AP. Re-provisioning only happens on explicit physical action (e.g., 3-second BOOT button long-press calling `wifiManager.resetSettings()`) or an authorized cloud command.
- **Cloud-Triggered Wi-Fi Clear (`ThingsLinkWiFiClear`)**: Chain `wifiClear.handlePropertySet(event)` inside your `onPropertySet` callback to accept top-level `{"wifi_clear": true}`, send `SUCCEEDED` acknowledgment first, and erase credentials after a configurable delay (`kDefaultDelayMs = 1500 ms`).

### 2. ESP32 BLE `protocomm Security 1` (`ThingsLinkBLEProvisioning`)

Available on BLE-capable ESP32 chips (`ESP32`, `ESP32-S3`, `ESP32-C3`, `ESP32-C6`; compile-time guarded by `THINGSLINK_HAS_BLE_PROVISIONING`):

- **Mandatory `Security 1` Encryption**: X25519 key exchange + per-device Proof-of-Possession (PoP, 8–64 visible ASCII chars, weak defaults rejected) + AES-256-CTR. Plaintext `Security 0` is intentionally unsupported.
- **Standard Service UUID**: `746c0001-9c4e-4b3a-a821-010000000001`.
- **Encrypted Custom Endpoints**:
  - `tc-device-info`: Exposes strictly 5 public fields (`profile_version`, `device_key`, `instance_id`, `chip_family`, `provisioning_mode`) only after `Security 1` handshake.
  - `tc-claim-context`: Receives optional cloud-claim correlation metadata with cross-project rejection and zero secret echoing.
- **Memory Policy**: Choose `BleMemoryPolicy::KeepReusable` (default, allows restarting BLE via long-press without reboot) or `BleMemoryPolicy::ReleaseBtMemoryOnSuccess` (reclaims Bluetooth SRAM after provisioning).
- **Provisioning Mutex (`ThingsLinkProvisioningLock`)**: Automatically prevents SoftAP and BLE provisioning from running simultaneously (`Error::Busy`).

---

## Examples Directory (16 Examples)

All 16 examples compile cleanly across ESP32 and ESP8266 targets:

| Category | Example | Description |
| --- | --- | --- |
| **01. Basic Connect** | [mqtt_v2_credentials](examples/01.Basic_Connect/mqtt_v2_credentials/mqtt_v2_credentials.ino) | Direct v2 credentials (`accessToken` + `projectKey`) over MQTTS `:8883` with periodic property reporting |
| **01. Basic Connect** | [mqtt_auto_certificate](examples/01.Basic_Connect/mqtt_auto_certificate/mqtt_auto_certificate.ino) | Dynamic project certificate provisioning (`POST /device/v1/certificate`) with auto MAC identity and rotation self-healing |
| **01. Basic Connect** | [mqtt_product_register](examples/01.Basic_Connect/mqtt_product_register/mqtt_product_register.ino) | Product-secret one-time registration with atomic NVS/LittleFS persistence and zero-HTTP warm boot |
| **01. Basic Connect** | [04_Connect_MqttWss](examples/01.Basic_Connect/04_Connect_MqttWss/04_Connect_MqttWss.ino) | Optional MQTT over WSS (`:443 /mqtt`) on ESP32 with graceful `Error::Unsupported` handling on ESP8266/ESP8285 |
| **02. Wi-Fi Provisioning** | [softap_web_and_api](examples/02.WiFi_Provisioning/softap_web_and_api/softap_web_and_api.ino) | Non-blocking SoftAP captive portal + 6 JSON APIs + 3 s long-press reset + cloud `wifi_clear` |
| **02. Wi-Fi Provisioning** | [ble_prov_security1](examples/02.WiFi_Provisioning/ble_prov_security1/ble_prov_security1.ino) | ESP32 BLE `protocomm Security 1` provisioning (`tc-device-info`, `tc-claim-context`, long-press restart; graceful fallback on non-BLE chips) |
| **03. MQTT Communicate** | [property_report_and_set](examples/03.MQTT_Communicate/property_report_and_set/property_report_and_set.ino) | Upstream property reporting and downstream `property/set` handling with reply acknowledgment |
| **03. MQTT Communicate** | [property_get](examples/03.MQTT_Communicate/property_get/property_get.ino) | Querying desired/reported device properties from the platform (`getProperties`) |
| **03. MQTT Communicate** | [event_report](examples/03.MQTT_Communicate/event_report/event_report.ino) | Reporting structured device events (`reportEvent`) with schema version validation |
| **03. MQTT Communicate** | [command_handle](examples/03.MQTT_Communicate/command_handle/command_handle.ino) | Receiving platform commands (`onCommand`) and replying (`replyCommand`) with deduplication |
| **03. MQTT Communicate** | [custom_data_stream](examples/03.MQTT_Communicate/custom_data_stream/custom_data_stream.ino) | Binary and text custom MQTT data stream publish/subscribe (`publishData` / `subscribeData`) |
| **03. MQTT Communicate** | [runtime_log_and_time](examples/03.MQTT_Communicate/runtime_log_and_time/runtime_log_and_time.ino) | Authenticated UTC time synchronization callback (`onTimeSynced`) and cloud runtime log reporting (`reportRuntimeLog`) |
| **04. IoT Tutorials** | [relay_smart_switch](examples/04.IoT_Tutorials/relay_smart_switch/relay_smart_switch.ino) | Complete smart switch tutorial combining physical button toggle, GPIO relay control, and shadow synchronization |
| **04. IoT Tutorials** | [sensor_temp_humidity](examples/04.IoT_Tutorials/sensor_temp_humidity/sensor_temp_humidity.ino) | Periodic telemetry reporting and threshold alarm event publishing for temperature/humidity sensors |
| **04. IoT Tutorials** | [http_ota_controlled](examples/04.IoT_Tutorials/http_ota_controlled/http_ota_controlled.ino) | Controlled HTTPS OTA command validation, heap preflight, Ack-before-disconnect, and dry-run safety guard |
| **04. IoT Tutorials** | [uart_dtu_passthrough](examples/04.IoT_Tutorials/uart_dtu_passthrough/uart_dtu_passthrough.ino) | Non-blocking UART-to-MQTTS transparent DTU bridge over custom data streams |

---

## Core API Quick Reference & Compile-Time Macros

### Core `ThingsLinkMQTT` Methods

- **Construction / Configuration**: `ThingsLinkMQTT(...)`, `withProjectCertificate(...)`, `withProductSecret(...)`, `configureV2Credentials(...)`, `configureMqttWssEndpoint(...)`, `setTransportMode(...)`, `setCACert(...)`, `setWifiCredentials(...)`, `setExternalWiFiManagement(...)`, `clearStoredCredentials()`
- **Lifecycle**: `loop()`, `disconnect()`, `reconnect()`, `isReady()`, `isWifiConnected()`, `isMqttConnected()`, `isTimeSynced()`, `state()`
- **Callbacks**: `onConnect(...)`, `onReady(...)`, `onDisconnect(...)`, `onTimeSynced(...)`, `onError(...)`, `onPropertySet(...)`, `onCommand(...)`, `onPropertyGetReply(...)`
- **Messaging & Utilities**: `reportProperty(...)`, `reportEvent(...)`, `getProperties(...)`, `replyPropertySet(...)`, `replyCommand(...)`, `publishData(...)`, `subscribeData(...)`, `unsubscribeData(...)`, `reportRuntimeLog(...)`, `reportDeviceInfo(...)`, `executeDelayed(...)`

### Compile-Time Capacity & Footprint Tuning (`ThingsLinkConfig.h`)

Override via compiler `-D` flags (e.g., `build_flags` in `platformio.ini`) to tune RAM usage on ESP8266 or large-payload ESP32 applications:

| Macro | ESP32 Default | ESP8266 Default | Allowed Range | Purpose |
| --- | ---: | ---: | --- | --- |
| `THINGSLINK_MAX_JSON_BYTES` | `4096` | `2048` | `[1024, 4096]` | Maximum MQTT JSON envelope size |
| `THINGSLINK_MAX_HTTP_RESPONSE_BYTES` | `4096` | `2048` | `[1024, 4096]` | Maximum HTTPS provisioning response buffer |
| `THINGSLINK_DEDUP_SLOTS` | `16` | `4` | `>= 1` | Downstream request deduplication cache slots |
| `THINGSLINK_MAX_DATA_SUBSCRIPTIONS` | `8` | `4` | `[1, 32]` | Custom data stream subscription slots |
| `THINGSLINK_MAX_DELAYED_TASKS` | `8` | `4` | `[1, 32]` | Non-blocking `executeDelayed()` timer slots |

---

## Security & Persistence Design Principles

- **Fail-Closed TLS**: Certificate and hostname verification are enabled by default for both MQTTS and HTTPS. Self-hosted CAs are configured via `client.setCACert(pem)`. Insecure LAN overrides require explicit opt-in via `allowInsecureDevelopment(true, ...)` and must never be enabled in production.
- **Zero Secret Logging & Memory Scrubbing**: Credentials (`accessToken`, `projectKey`, `productSecret`, BLE `PoP`, `claim_token`, Wi-Fi password) are never emitted to debug logs, HTTP status APIs, or BLE info endpoints, and temporary buffers are wiped with `secureZero()`.
- **Integrity-Checked Persistence**:
  - **ESP32**: Stored in NVS (`Esp32NvsStorage` / `Esp32NvsWifiStorage`) with magic headers, schema versions, CRC32 checksums, and mandatory read-back verification after writes.
  - **ESP8266**: Stored in LittleFS (`Esp8266LittleFsStorage` / `Esp8266LittleFsWifiStorage`) using atomic temp-file write + rename + CRC32 verification, with `setAutoFormat(false)` enforced so corrupt mount states never silently wipe application user files.

---

## Self-Testing & Multi-Board Compilation Verification

Contributors and integrators can verify the SDK locally without hardware:

```bash
# 1. Host unit tests (ASan + UBSan), <= 1024 B stack-frame gate, and ESP32/ESP8266 stub checks
python3 tests/run_host_tests.py

# 2. Preview multi-chip arduino-cli compilation matrix (5 ESP32 + 2 ESP8266 boards x 16 examples)
python3 tests/compile_all_matrices.py --dry-run

# 3. Run real arduino-cli compilation (requires arduino-cli + esp32:esp32 / esp8266:esp8266 cores)
python3 tests/compile_all_matrices.py
# Or filter a single board & example:
python3 tests/compile_esp32_matrix.py --board esp32s3 --example ble_prov_security1
python3 tests/compile_esp8266_matrix.py --board nodemcuv2 --example softap_web_and_api
```

---

## License

Released under the [Apache License 2.0](LICENSE).
