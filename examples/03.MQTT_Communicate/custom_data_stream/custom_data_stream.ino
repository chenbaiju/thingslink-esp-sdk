/*
 * ThingsLink ESP SDK - Exact DATA Stream Passthrough (up/data/{streamSuffix} & down/data/{streamSuffix})
 *
 * Demonstrates:
 *   - Exact downlink DATA subscription via subscribeData("modbus/ch1", ...)
 *     (ThingsLink EMQX ACL denies broad "down/#" subscriptions when DATA streams are bound
 *      to a device type, so the SDK subscribes only exact control topics plus explicit DATA topics.)
 *   - Publishing both a QoS 1 text frame and a QoS 0 binary frame via publishData()
 *
 * Topic Route Note:
 *   - Default ThingsLink DATA streams use up/data/<identifier> and down/data/<identifier>/set
 *     (so subscribing to a default stream passes "<identifier>/set" to subscribeData()).
 *   - Multi-segment suffixes shown here (e.g. "modbus/ch1") correspond to advanced custom literal
 *     MQTT topic pairs configured in the console.
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdint>
#include <cstdio>

using namespace thingslink::esp;

static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_data_demo_001";

static constexpr const char* kDownlinkStream = "modbus/ch1";
static constexpr const char* kBinaryUplinkStream = "telemetry/raw";
static constexpr unsigned long kPublishIntervalMs = 8000UL;

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static unsigned long gLastPublishMs = 0UL;
static std::uint32_t gFrameCounter = 0U;

static void onDataMessage(const DataMessageEvent& event, void*) {
  Serial.printf("[ThingsLink] DATA downlink stream=%.*s len=%lu\n",
                static_cast<int>(event.streamSuffix.size()), event.streamSuffix.data(),
                static_cast<unsigned long>(event.length));
}

static void onReady(void*) {
  Serial.println("[ThingsLink] Ready for exact DATA stream pub/sub");
  gLastPublishMs = millis() - kPublishIntervalMs;
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting custom DATA stream example");

  // Optional custom CA / dev override:
  // client.setCACert(kPrivateCaPem);
  // client.allowInsecureDevelopment(true, false);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onReady(onReady);
  client.onError(onError);

  // Register exact DATA downlink subscription; automatically re-subscribed on reconnect.
  const Error subErr = client.subscribeData(kDownlinkStream, onDataMessage);
  Serial.printf("[ThingsLink] subscribeData(%s) err=%u\n",
                kDownlinkStream, static_cast<unsigned>(subErr));
}

void loop() {
  client.loop();

  if (!client.isReady()) {
    return;
  }

  const unsigned long nowMs = millis();
  if (nowMs - gLastPublishMs >= kPublishIntervalMs) {
    gLastPublishMs = nowMs;
    ++gFrameCounter;

    if ((gFrameCounter % 2U) == 1U) {
      // QoS 1 text frame on up/data/modbus/ch1
      char text[96]{};
      const int n = std::snprintf(text, sizeof(text), "FRAME=%lu,STATUS=OK",
                                  static_cast<unsigned long>(gFrameCounter));
      if (n > 0 && static_cast<std::size_t>(n) < sizeof(text)) {
        const Error err = client.publishData(
            kDownlinkStream,
            std::string_view(text, static_cast<std::size_t>(n)),
            /*qos=*/1U);
        Serial.printf("[ThingsLink] publishData(text, QoS 1) err=%u\n",
                      static_cast<unsigned>(err));
      }
    } else {
      // QoS 0 binary frame on up/data/telemetry/raw
      const std::uint8_t binaryFrame[8] = {
          0xAAU,
          0x55U,
          static_cast<std::uint8_t>((gFrameCounter >> 24) & 0xFFU),
          static_cast<std::uint8_t>((gFrameCounter >> 16) & 0xFFU),
          static_cast<std::uint8_t>((gFrameCounter >> 8) & 0xFFU),
          static_cast<std::uint8_t>(gFrameCounter & 0xFFU),
          0x01U,
          0x00U,
      };
      const Error err = client.publishData(
          kBinaryUplinkStream, binaryFrame, sizeof(binaryFrame), /*qos=*/0U);
      Serial.printf("[ThingsLink] publishData(binary, QoS 0) err=%u\n",
                    static_cast<unsigned>(err));
    }
  }
}
