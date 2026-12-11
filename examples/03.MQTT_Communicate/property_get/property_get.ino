/*
 * ThingsLink ESP SDK - Active Property Read (up/property/get -> down/property/get/reply)
 *
 * Demonstrates:
 *   - Requesting selected cloud property keys via getProperties()
 *   - Correlating responses in onPropertyGetReply() via 32-char hex requestId
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstring>

using namespace thingslink::esp;

static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_prop_get_001";

static constexpr unsigned long kPollIntervalMs = 30000UL;

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static char gPendingRequestId[33]{};
static unsigned long gLastQueryMs = 0UL;

static void sendPropertyGet() {
  // Pass specific keys, or call client.getProperties(nullptr, 0, &gPendingRequestId) for all keys.
  static constexpr std::string_view kKeys[] = {"relay", "targetTemp"};
  const Error err = client.getProperties(kKeys, 2U, &gPendingRequestId);
  if (err == Error::Ok) {
    Serial.printf("[ThingsLink] property/get sent requestId=%s\n", gPendingRequestId);
  } else {
    gPendingRequestId[0] = '\0';
    Serial.printf("[ThingsLink] getProperties failed err=%u\n", static_cast<unsigned>(err));
  }
}

static void onPropertyGetReply(const PropertyGetReplyEvent& event, void*) {
  const bool matched =
      (gPendingRequestId[0] != '\0') &&
      (event.requestId == std::string_view(gPendingRequestId));
  Serial.printf("[ThingsLink] property/get/reply id=%.*s matched=%s body=%.*s\n",
                static_cast<int>(event.requestId.size()), event.requestId.data(),
                matched ? "yes" : "no",
                static_cast<int>(event.bodyJson.size()), event.bodyJson.data());
  if (matched) {
    gPendingRequestId[0] = '\0';
  }
}

static void onReady(void*) {
  Serial.println("[ThingsLink] Ready; querying cloud properties");
  gLastQueryMs = millis();
  sendPropertyGet();
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting property/get example");

  // Optional custom CA / dev override:
  // client.setCACert(kPrivateCaPem);
  // client.allowInsecureDevelopment(true, false);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onReady(onReady);
  client.onPropertyGetReply(onPropertyGetReply);
  client.onError(onError);
}

void loop() {
  client.loop();

  if (!client.isReady()) {
    return;
  }

  const unsigned long nowMs = millis();
  if (nowMs - gLastQueryMs >= kPollIntervalMs) {
    gLastQueryMs = nowMs;
    sendPropertyGet();
  }
}
