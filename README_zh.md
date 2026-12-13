# ThingsLink ESP SDK（`ThingsLink_ESP_SDK`）

[English](README.md) | 简体中文

[![License](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![Platforms](https://img.shields.io/badge/Platforms-ESP32%20%7C%20ESP8266-green.svg)](#支持硬件与推荐分区表)
[![Standard](https://img.shields.io/badge/C%2B%2B-C%2B%2B17%20(-fno--exceptions%20-fno--rtti)-orange.svg)](#核心亮点)

面向 **ESP32** 与 **ESP8266** 的轻量级、零强制依赖 ThingsLink 物联网设备端 SDK，默认以强校验 MQTTS / HTTPS 接入 ThingsLink 平台。

---

## 核心亮点

- **零强制第三方依赖**：仅依赖官方 Arduino-ESP32 或 Arduino-ESP8266 内核即可直接编译运行；`ArduinoJson` 仅在用户工程已安装时通过 `__has_include(<ArduinoJson.h>)` 可选启用。
- **纯 C++17 协议内核**：严格无异常、无 RTTI（`-fno-exceptions -fno-rtti`），`-Os` 下单函数栈帧受限于 `<= 1024 B`，无无界动态 JSON 分配，内置协议强校验与下行请求去重。
- **默认 TLS Fail-Closed 强校验**：MQTTS（`:8883`）、可选 MQTT over WSS（ESP32 全系 `:443 /mqtt`）与 HTTPS 凭据签发默认强制校验证书链与主机名，支持通过 `setCACert()` 注入私有/自建根 CA。
- **全非阻塞状态机**：只需在 `loop()` 中周期调用 `client.loop()`，自动推进 Wi-Fi 指数退避重连、MQTTS 建连、核心主题订阅、认证单调 UTC 对时、延迟任务与凭据轮换自愈。
- **双平台统一 API**：一套接口无缝覆盖 **ESP32**（ESP32 / S2 / S3 / C3 / C6）与 **ESP8266 / ESP8285**。
- **内置双模 Wi-Fi 配网**：提供跨平台非阻塞 **SoftAP 强制门户网页 + JSON API**，以及 ESP32 专属 **BLE `protocomm Security 1`**（X25519 + PoP + AES-256-CTR）加密配网，并内置配网互斥锁（`ThingsLinkProvisioningLock`）。

---

## 支持硬件与推荐分区表

| 芯片系列 | 支持型号 / 开发板 | 内核 / 框架 | BLE Security 1 | 推荐 Flash / 分区表 |
| --- | --- | --- | --- | --- |
| **ESP32** | ESP32、ESP32-S3、ESP32-C3、ESP32-C6 | Arduino-ESP32 2.x (IDF 4.4) / 3.x (IDF 5.x) | 支持 | 非 BLE 示例用默认 4MB；BLE 示例推荐 **`min_spiffs`**（1.9 MB APP）或 8MB+ 分区表 |
| **ESP32-S2** | ESP32-S2 | Arduino-ESP32 2.x / 3.x | 编译期优雅降级（`THINGSLINK_HAS_BLE_PROVISIONING == 0`） | 默认 4MB |
| **ESP8266** | NodeMCU v2 (ESP-12E/F)、ESP8285 | Arduino-ESP8266 3.x（BearSSL + LittleFS） | 编译期优雅降级（`THINGSLINK_HAS_BLE_PROVISIONING == 0`） | 4MB（`1MB`+ 文件系统）或 1MB（ESP8285） |

### 典型 Flash / RAM 占用参考

| 目标配置 | Flash（程序存储） | 全局 RAM | 说明 |
| --- | --- | --- | --- |
| ESP32 / S3 / C3 / C6（非 BLE 示例） | 约 0.95 – 1.25 MB | 约 50 – 100 KB | 适配默认 4MB（1.3 MB APP）分区 |
| ESP32 / S3 / C3 / C6（BLE `Security 1` 示例） | 约 1.37 – 1.89 MB | 约 95 – 118 KB | S3/C3/C6（NimBLE）约 1.37–1.66 MB，经典 ESP32（Bluedroid）约 1.89 MB；4MB+ 模组须选 `PartitionScheme=min_spiffs`（1.9 MB APP） |
| ESP8266 / ESP8285（BearSSL + SoftAP） | 约 420 – 480 KB | 约 50 – 60 KB | 默认采用紧凑配置（`THINGSLINK_MAX_JSON_BYTES=2048`） |

---

## 安装方式

本库**无需安装任何强制第三方依赖**；若您的应用已引入 `ArduinoJson`，SDK 会自动启用可选互操作辅助能力。

### Arduino IDE

可通过 GitHub 立即安装：

1. **ZIP 导入**：前往 <https://github.com/chenbaiju/thingslink-esp-sdk> 点击 **Code -> Download ZIP** 下载压缩包，在 Arduino IDE 中选择 **项目 -> 加载库 -> 添加 .ZIP 库...** 导入。
2. **Git 克隆**：直接克隆到 Arduino `libraries` 目录：
   ```bash
   git clone https://github.com/chenbaiju/thingslink-esp-sdk.git ~/Documents/Arduino/libraries/ThingsLink_ESP_SDK
   ```
   *（后续上架 Arduino Library Manager 后，亦支持在库管理器中直接搜索 `ThingsLink_ESP_SDK` 安装。）*
3. 在 **工具 -> 开发板** 中选择对应的 ESP32 或 ESP8266 开发板。
4. 在 4MB ESP32 模组上编译 `ble_prov_security1` 示例时，请将 **工具 -> Partition Scheme** 设为 **Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)**。

### PlatformIO

在 `platformio.ini` 中直接引用 GitHub 仓库地址即可（无需额外 `lib_deps`）：

```ini
[env:esp32s3]
platform = espressif32
board = esp32-s3-devkitc-1
framework = arduino
board_build.partitions = min_spiffs.csv
lib_deps =
  https://github.com/chenbaiju/thingslink-esp-sdk.git#v0.1.0
```

ESP8266 示例配置：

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

## 5 分钟快速上手

仅需 `#include <ThingsLink.h>`，按您的业务场景选择以下任一设备接入模式：

### 模式 1：直连 v2 凭据（一机一密）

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
  // 私有部署可通过 setCACert() 指定自定义根 CA 证书：
  // client.setCACert(kRootCaPem);
  client.setWifiCredentials("YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD");
  client.onReady([](void*) {
    Serial.println("[ThingsLink] 设备已就绪且完成 UTC 对时");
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

### 模式 2：项目动态取证（`withProjectCertificate`）

适合批量烧录同一固件：设备可留空 `deviceKey` 自动派生稳定硬件标识（`esp32_<EFUSE_MAC>`），首次上电经 `POST /device/v1/certificate` 获取凭据并原子持久化，后续热启动零 HTTP 直连，且在服务端凭据轮换时自动重新取证自愈：

```cpp
#include <Arduino.h>
#include <ThingsLink.h>

using namespace thingslink::esp;

static ThingsLinkMQTT client = ThingsLinkMQTT::withProjectCertificate(
    "mqtt.example.thingslink.io",
    "https://api.example.thingslink.io",
    "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET",
    "",   // 留空自动派生 "esp32_<12位十六进制MAC>"
    "",   // 可选 typeKey（与 productIdentifier 二选一）
    "");  // 可选 productIdentifier

void setup() {
  Serial.begin(115200);
  client.setWifiCredentials("YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD");
}

void loop() {
  client.loop();
}
```

### 模式 3：一型一密注册（`withProductSecret`）

冷启动通过 HTTPS（`POST /api/v1/emqx/register` 或 `/register-by-product-identifier`）一次性注册，原子写入持久化存储并执行逐字节回读校验后才连接 MQTT；重启热启动零 HTTP 恢复：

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

### 可选：MQTT over WSS（`:443 /mqtt`，仅 ESP32 全系）

当现场网络防火墙屏蔽出站 `8883` 端口时，ESP32 全系设备可在任意鉴权模式（v2、Legacy、项目证书、一型一密）之上启用可选 MQTT over WSS：

```cpp
// 解析 wss://host[:port][/path]（默认端口 443、默认路径 "/mqtt"），
// 强制 TLS 1.2+ 校验，绝不静默降级为明文 ws://：
const Error err = client.configureMqttWssEndpoint("wss://mqtt.example.thingslink.io/mqtt");
// 或显式切换传输模式与路径：
// client.setTransportMode(TransportMode::MqttWss, "/mqtt");
```

> **平台支持边界**：**ESP32 全系**（`ESP32`、`S2`、`S3`、`C3`、`C6`）完整支持 MQTT over WSS；**ESP8266 / ESP8285** 明确不支持 WSS，调用 `configureMqttWssEndpoint()`、`setTransportMode(TransportMode::MqttWss, ...)` 或 `StreamMqttTransport::connect()` 均会 fail-closed 返回 `Error::Unsupported`（绝不静默降级为 TCP/TLS 或明文 `ws://`）。

---

## Wi-Fi 配网指南

### 1. SoftAP 网页门户 + JSON API（`ThingsLinkWiFiManager`）

同时支持 **ESP32** 与 **ESP8266**，全程非阻塞：

- **内置强制门户网页与 6 个 JSON API**：
  - `GET /api/info`（返回 20 项公开设备与网络状态，零敏感字段）
  - `GET /api/provisioning`
  - `GET /api/wifilist`
  - `POST /api/wifisave`
  - `GET /api/wifistatus`（连接成功后保留 3 秒优雅关闭窗口，确保配网客户端可靠读到成功状态）
  - `POST /api/reset`
- **10 分钟断路由防误开 AP 护栏**：一旦设备已保存 Wi-Fi 凭据，路由器临时断电或断网时，SDK 仅通过 `ThingsLinkWiFiRetry` 在后台指数退避重连，**绝不会**静默重开开放热点；仅在用户显式长按物理按键（调用 `wifiManager.resetSettings()`）或收到云端授权指令时才重进配网模式。
- **云端远程清网（`ThingsLinkWiFiClear`）**：在 `onPropertySet` 回调开头接入 `wifiClear.handlePropertySet(event)`，识别顶层 `{"wifi_clear": true}` 后先回复 `SUCCEEDED`，经延迟窗口（默认 `kDefaultDelayMs = 1500 ms`）后再清空 Wi-Fi 凭据并重开配网。

### 2. ESP32 BLE `protocomm Security 1`（`ThingsLinkBLEProvisioning`）

适用于具备蓝牙硬件的 ESP32 系列芯片（`ESP32`、`ESP32-S3`、`ESP32-C3`、`ESP32-C6`；由编译期宏 `THINGSLINK_HAS_BLE_PROVISIONING` 自动守卫）：

- **强制 `Security 1` 加密**：X25519 密钥协商 + 一机一码校验码（PoP，8–64 位可见非空白 ASCII，拒绝弱默认口令）+ AES-256-CTR 加密传输，刻意禁用明文 `Security 0`。
- **标准服务 UUID**：`746c0001-9c4e-4b3a-a821-010000000001`。
- **加密自定义端点**：
  - `tc-device-info`：仅在 `Security 1` 握手完成后返回严格 5 字段公开设备身份（`profile_version`、`device_key`、`instance_id`、`chip_family`、`provisioning_mode`）。
  - `tc-claim-context`：接收端云认领上下文，跨项目拒绝且零秘密日志回显。
- **内存策略**：默认 `BleMemoryPolicy::KeepReusable`（支持长按重开 BLE 无需重启），内存受限应用可选 `BleMemoryPolicy::ReleaseBtMemoryOnSuccess` 在配网完成后释放蓝牙控制器 SRAM。
- **配网互斥锁（`ThingsLinkProvisioningLock`）**：防止 SoftAP 与 BLE 配网并发开启（并发请求统一返回 `Error::Busy`）。

---

## 16 个示例全目录导航

全部 16 个示例均已通过 ESP32 与 ESP8266 双平台编译验证：

| 分类 | 示例 | 说明 |
| --- | --- | --- |
| **01. 基础接入** | [mqtt_v2_credentials](examples/01.Basic_Connect/mqtt_v2_credentials/mqtt_v2_credentials.ino) | 直连 v2 凭据（`accessToken` + `projectKey`）MQTTS `:8883` 接入与周期属性上报 |
| **01. 基础接入** | [mqtt_auto_certificate](examples/01.Basic_Connect/mqtt_auto_certificate/mqtt_auto_certificate.ino) | 项目动态取证（`POST /device/v1/certificate`）、MAC 自动派生与凭据轮换自愈 |
| **01. 基础接入** | [mqtt_product_register](examples/01.Basic_Connect/mqtt_product_register/mqtt_product_register.ino) | 一型一密一次性注册、原子持久化与热启动零 HTTP 恢复 |
| **01. 基础接入** | [04_Connect_MqttWss](examples/01.Basic_Connect/04_Connect_MqttWss/04_Connect_MqttWss.ino) | 可选 MQTT over WSS（`:443 /mqtt`，ESP32 全系支持，ESP8266/8285 优雅处理 `Error::Unsupported`） |
| **02. Wi-Fi 配网** | [softap_web_and_api](examples/02.WiFi_Provisioning/softap_web_and_api/softap_web_and_api.ino) | 非阻塞 SoftAP 网页 + 6 个 JSON API + 3 秒长按重置 + 云端 `wifi_clear` |
| **02. Wi-Fi 配网** | [ble_prov_security1](examples/02.WiFi_Provisioning/ble_prov_security1/ble_prov_security1.ino) | ESP32 BLE `protocomm Security 1` 配网（`tc-device-info`、`tc-claim-context`、长按重开；无 BLE 芯片编译期优雅降级） |
| **03. MQTT 业务通信** | [property_report_and_set](examples/03.MQTT_Communicate/property_report_and_set/property_report_and_set.ino) | 设备属性上报与云端 `property/set` 下行处理及回执 |
| **03. MQTT 业务通信** | [property_get](examples/03.MQTT_Communicate/property_get/property_get.ino) | 主动向平台拉取最新属性状态（`getProperties`） |
| **03. MQTT 业务通信** | [event_report](examples/03.MQTT_Communicate/event_report/event_report.ino) | 上报结构化设备事件（`reportEvent`）与版本校验 |
| **03. MQTT 业务通信** | [command_handle](examples/03.MQTT_Communicate/command_handle/command_handle.ino) | 接收云端指令（`onCommand`）、幂等去重与结果回复（`replyCommand`） |
| **03. MQTT 业务通信** | [custom_data_stream](examples/03.MQTT_Communicate/custom_data_stream/custom_data_stream.ino) | 自定义二进制/文本 MQTT 数据流收发（`publishData` / `subscribeData`） |
| **03. MQTT 业务通信** | [runtime_log_and_time](examples/03.MQTT_Communicate/runtime_log_and_time/runtime_log_and_time.ino) | 认证 UTC 对时回调（`onTimeSynced`）与云端运行日志上报（`reportRuntimeLog`） |
| **04. 物联网综合教程** | [relay_smart_switch](examples/04.IoT_Tutorials/relay_smart_switch/relay_smart_switch.ino) | 智能开关实战：本地按键翻转、继电器 GPIO 控制与云端影子同步 |
| **04. 物联网综合教程** | [sensor_temp_humidity](examples/04.IoT_Tutorials/sensor_temp_humidity/sensor_temp_humidity.ino) | 温湿度传感器周期遥测上报与超阈值告警事件发布 |
| **04. 物联网综合教程** | [http_ota_controlled](examples/04.IoT_Tutorials/http_ota_controlled/http_ota_controlled.ino) | 受控 HTTPS OTA 指令校验、可用堆前置检查、先回执后断连与默认试运行保护 |
| **04. 物联网综合教程** | [uart_dtu_passthrough](examples/04.IoT_Tutorials/uart_dtu_passthrough/uart_dtu_passthrough.ino) | 基于自定义数据流的非阻塞串口透传（UART DTU）网关示例 |

---

## 核心 API 速查与编译期裁剪宏

### `ThingsLinkMQTT` 常用方法

- **构造与配置**：`ThingsLinkMQTT(...)`、`withProjectCertificate(...)`、`withProductSecret(...)`、`configureV2Credentials(...)`、`configureMqttWssEndpoint(...)`、`setTransportMode(...)`、`setCACert(...)`、`setWifiCredentials(...)`、`setExternalWiFiManagement(...)`、`clearStoredCredentials()`
- **生命周期与状态**：`loop()`、`disconnect()`、`reconnect()`、`isReady()`、`isWifiConnected()`、`isMqttConnected()`、`isTimeSynced()`、`state()`
- **回调注册**：`onConnect(...)`、`onReady(...)`、`onDisconnect(...)`、`onTimeSynced(...)`、`onError(...)`、`onPropertySet(...)`、`onCommand(...)`、`onPropertyGetReply(...)`
- **业务收发与定时**：`reportProperty(...)`、`reportEvent(...)`、`getProperties(...)`、`replyPropertySet(...)`、`replyCommand(...)`、`publishData(...)`、`subscribeData(...)`、`unsubscribeData(...)`、`reportRuntimeLog(...)`、`reportDeviceInfo(...)`、`executeDelayed(...)`

### 编译期容量裁剪宏（`ThingsLinkConfig.h`）

可通过编译器 `-D` 宏（如 `platformio.ini` 中的 `build_flags`）按需裁剪 ESP8266 内存占用或扩展 ESP32 负载上限：

| 宏定义 | ESP32 默认值 | ESP8266 默认值 | 允许范围 | 说明 |
| --- | ---: | ---: | --- | --- |
| `THINGSLINK_MAX_JSON_BYTES` | `4096` | `2048` | `[1024, 4096]` | 单条 MQTT JSON 消息最大字节数 |
| `THINGSLINK_MAX_HTTP_RESPONSE_BYTES` | `4096` | `2048` | `[1024, 4096]` | HTTPS 凭据签发响应最大缓冲区 |
| `THINGSLINK_DEDUP_SLOTS` | `16` | `4` | `>= 1` | 下行请求去重缓存槽位数 |
| `THINGSLINK_MAX_DATA_SUBSCRIPTIONS` | `8` | `4` | `[1, 32]` | 自定义数据流最大订阅数量 |
| `THINGSLINK_MAX_DELAYED_TASKS` | `8` | `4` | `[1, 32]` | 非阻塞 `executeDelayed()` 定时任务槽位数 |

---

## 安全与持久化设计原则

- **TLS Fail-Closed**：MQTTS 与 HTTPS 均默认开启证书链与主机名校验；私有部署通过 `client.setCACert(pem)` 固定根 CA。仅限局域网开发调试的降级选项必须显式调用 `allowInsecureDevelopment(true, ...)`，严禁用于生产固件。
- **零秘密日志与内存清零**：所有敏感凭据（`accessToken`、`projectKey`、`productSecret`、BLE `PoP`、`claim_token`、Wi-Fi 密码）绝不写入串口日志、SoftAP 状态接口或 BLE 公开端点，使用完毕后经 `secureZero()` 清零。
- **CRC32 完整性校验持久化**：
  - **ESP32**：通过 NVS（`Esp32NvsStorage` / `Esp32NvsWifiStorage`）写入带魔数头、版本号与 CRC32 校验的二进制记录，写入后强制执行逐字节回读校验。
  - **ESP8266**：通过 LittleFS（`Esp8266LittleFsStorage` / `Esp8266LittleFsWifiStorage`）采用临时文件原子写入 + 重命名 + CRC32 校验，且显式设置 `setAutoFormat(false)`，避免异常挂载时误格式化用户应用数据区。

---

## 开发者自测与多板编译验证

无需连接物理开发板即可运行全套宿主单测与多芯片编译矩阵：

```bash
# 1. 宿主单测（ASan + UBSan）、<= 1024 B 栈帧门禁与 ESP32/ESP8266 双平台桩编译检查
python3 tests/run_host_tests.py

# 2. 预览多芯片 arduino-cli 编译矩阵（5 款 ESP32 + 2 款 ESP8266 x 16 示例）
python3 tests/compile_all_matrices.py --dry-run

# 3. 执行真实 arduino-cli 交叉编译（需本地已安装 arduino-cli 与对应 esp32 / esp8266 核心）
python3 tests/compile_all_matrices.py
# 或按芯片与示例定向抽验：
python3 tests/compile_esp32_matrix.py --board esp32s3 --example ble_prov_security1
python3 tests/compile_esp8266_matrix.py --board nodemcuv2 --example softap_web_and_api
```

---

## 许可证

本项目基于 [Apache License 2.0](LICENSE) 开源发布。
