/*
 * ThingsLink ESP SDK - Cloud Command Handling (down/command/+ -> up/command/{id}/reply)
 *
 * Demonstrates:
 *   - Receiving validated down/command/{commandId} envelopes in onCommand()
 *   - Reading commandId (UUIDv7), commandKey, inputJson, and attempt
 *   - Replying via replyCommand() with ReplyStatus::Success or ReplyStatus::Failed
 *   - Note: ThingsLinkMQTT maintains a built-in 16-slot idempotent deduplication ring.
 *     If the broker redelivers a duplicate QoS 1 commandId, the SDK automatically suppresses
 *     duplicate callback invocation and replays the cached reply bytes verbatim.
 */

#include <Arduino.h>
#include <ThingsLink.h>

#include <cstdio>

using namespace thingslink::esp;

static constexpr const char* kWifiSsid = "YOUR_WIFI_SSID";
static constexpr const char* kWifiPassword = "YOUR_WIFI_PASSWORD";

static constexpr const char* kMqttHost = "mqtt.example.thingslink.io";
static constexpr const char* kAccessToken = "YOUR_ACCESS_TOKEN_64_HEX";
static constexpr const char* kProjectKey = "tlp1.your_project.YOUR_43_CHAR_BASE64URL_SECRET";
static constexpr const char* kDeviceKey = "esp32_cmd_demo_001";

static ThingsLinkMQTT client(kMqttHost, kAccessToken, kProjectKey, kDeviceKey);
static bool gRelayState = false;

static void onCommand(const CommandEvent& event, void*) {
  Serial.printf("[ThingsLink] command id=%.*s key=%.*s attempt=%lu input=%.*s\n",
                static_cast<int>(event.commandId.size()), event.commandId.data(),
                static_cast<int>(event.commandKey.size()), event.commandKey.data(),
                static_cast<unsigned long>(event.attempt),
                static_cast<int>(event.inputJson.size()), event.inputJson.data());

  if (event.commandKey == "ping") {
    char outJson[96]{};
    const int n = std::snprintf(outJson, sizeof(outJson), "{\"pong\":true,\"uptimeMs\":%lu}",
                                millis());
    const std::string_view outView =
        (n > 0 && static_cast<std::size_t>(n) < sizeof(outJson))
            ? std::string_view(outJson, static_cast<std::size_t>(n))
            : std::string_view("{\"pong\":true}");
    const Error err = client.replyCommand(event.commandId, ReplyStatus::Success, outView);
    Serial.printf("[ThingsLink] replyCommand(ping) err=%u\n", static_cast<unsigned>(err));
    return;
  }

  if (event.commandKey == "set_relay") {
    const bool turnOn = event.inputJson.find("\"state\":true") != std::string_view::npos;
    const bool turnOff = event.inputJson.find("\"state\":false") != std::string_view::npos;
    if (!turnOn && !turnOff) {
      const Error err = client.replyCommand(
          event.commandId, ReplyStatus::Failed, "{}",
          "INVALID_INPUT", "Expected boolean field 'state'");
      Serial.printf("[ThingsLink] replyCommand(set_relay, Failed) err=%u\n",
                    static_cast<unsigned>(err));
      return;
    }

    gRelayState = turnOn;
    char outJson[64]{};
    const int n = std::snprintf(outJson, sizeof(outJson), "{\"state\":%s}",
                                gRelayState ? "true" : "false");
    const std::string_view outView =
        (n > 0 && static_cast<std::size_t>(n) < sizeof(outJson))
            ? std::string_view(outJson, static_cast<std::size_t>(n))
            : std::string_view("{}");
    const Error err = client.replyCommand(event.commandId, ReplyStatus::Success, outView);
    Serial.printf("[ThingsLink] replyCommand(set_relay, Success) err=%u\n",
                  static_cast<unsigned>(err));
    return;
  }

  const Error err = client.replyCommand(
      event.commandId, ReplyStatus::Failed, "{}",
      "UNSUPPORTED_COMMAND", "Command key is not handled by this firmware");
  Serial.printf("[ThingsLink] replyCommand(unknown, Failed) err=%u\n",
                static_cast<unsigned>(err));
}

static void onReady(void*) {
  Serial.println("[ThingsLink] Ready; waiting for cloud commands on down/command/+");
}

static void onError(Error err, const char* detail, void*) {
  Serial.printf("[ThingsLink] Error code=%u detail=%s\n",
                static_cast<unsigned>(err),
                (detail != nullptr) ? detail : "");
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n[ThingsLink] Booting command handling example");

  // Optional custom CA / dev override:
  // client.setCACert(kPrivateCaPem);
  // client.allowInsecureDevelopment(true, false);

  client.setWifiCredentials(kWifiSsid, kWifiPassword);
  client.enableDebuggingMessages(true);
  client.onReady(onReady);
  client.onCommand(onCommand);
  client.onError(onError);
}

void loop() {
  client.loop();
}
