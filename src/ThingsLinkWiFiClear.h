#ifndef THINGSLINK_ESP_SDK_WIFI_CLEAR_H
#define THINGSLINK_ESP_SDK_WIFI_CLEAR_H

#include "ThingsLinkConfig.h"
#include "ThingsLinkMQTT.h"
#include "ThingsLinkProtocol.h"
#include "ThingsLinkWiFiManager.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace thingslink::esp {

// Optional cloud-triggered Wi-Fi clear helper.
// Never interferes with property/set unless explicitly registered via begin() or handlePropertySet().
class ThingsLinkWiFiClear {
 public:
  using ResetActionCallback = void (*)(void* ctx);

  static constexpr std::uint64_t kDefaultDelayMs = 1500ULL;

  ThingsLinkWiFiClear(ThingsLinkMQTT& client,
                      ThingsLinkWiFiManager& wifiManager,
                      ResetActionCallback afterClearCb = nullptr,
                      void* ctx = nullptr,
                      std::uint64_t delayMs = kDefaultDelayMs) noexcept
      : client_(client),
        wifiManager_(wifiManager),
        afterClearCb_(afterClearCb),
        ctx_(ctx),
        delayMs_(delayMs) {}

  ThingsLinkWiFiClear(const ThingsLinkWiFiClear&) = delete;
  ThingsLinkWiFiClear& operator=(const ThingsLinkWiFiClear&) = delete;
  ThingsLinkWiFiClear(ThingsLinkWiFiClear&&) = delete;
  ThingsLinkWiFiClear& operator=(ThingsLinkWiFiClear&&) = delete;

  void begin() noexcept {
    client_.onPropertySet(&ThingsLinkWiFiClear::onPropertySetThunk, this);
  }

  // Returns true when event contains top-level "wifi_clear": true and was handled.
  // Returns false for all other property/set payloads so caller business logic can proceed.
  bool handlePropertySet(const PropertySetEvent& event) noexcept {
    if (!hasTopLevelWifiClearTrue(event.propertiesJson)) {
      return false;
    }
    if (pending_) {
      // Reply cleanly to any distinct requestId arriving during the reset delay window
      // without scheduling a second reset action.
      (void)client_.replyPropertySet(
          event.requestId, ReplyStatus::Success, "{\"wifi_clear\":true}");
      return true;
    }

    const Error replyErr = client_.replyPropertySet(
        event.requestId, ReplyStatus::Success, "{\"wifi_clear\":true}");
    if (replyErr != Error::Ok) {
      return true;
    }

    pending_ = true;
    const Error delayErr =
        client_.executeDelayed(delayMs_, &ThingsLinkWiFiClear::onDelayedResetThunk, this);
    if (delayErr != Error::Ok) {
      executeResetNow();
    }
    return true;
  }

  bool isPending() const noexcept { return pending_; }

  static bool hasTopLevelWifiClearTrue(std::string_view propertiesJson) noexcept {
    if (validateJson(propertiesJson) != Error::Ok) {
      return false;
    }
    std::size_t pos = 0;
    skipWs(propertiesJson, pos);
    if (pos >= propertiesJson.size() || propertiesJson[pos] != '{') {
      return false;
    }
    ++pos;
    skipWs(propertiesJson, pos);
    if (pos < propertiesJson.size() && propertiesJson[pos] == '}') {
      return false;
    }

    for (;;) {
      skipWs(propertiesJson, pos);
      const std::size_t keyStart = pos;
      if (!skipString(propertiesJson, pos)) {
        return false;
      }
      const std::string_view rawKey = propertiesJson.substr(keyStart, pos - keyStart);

      skipWs(propertiesJson, pos);
      if (pos >= propertiesJson.size() || propertiesJson[pos] != ':') {
        return false;
      }
      ++pos;
      skipWs(propertiesJson, pos);
      const std::size_t valStart = pos;
      if (!skipValue(propertiesJson, pos)) {
        return false;
      }
      const std::string_view valSlice = propertiesJson.substr(valStart, pos - valStart);

      if (jsonKeyEqualsAscii(rawKey, "wifi_clear")) {
        return valSlice == "true";
      }

      skipWs(propertiesJson, pos);
      if (pos < propertiesJson.size() && propertiesJson[pos] == ',') {
        ++pos;
        continue;
      }
      break;
    }
    return false;
  }

 private:
  static void onPropertySetThunk(const PropertySetEvent& event, void* ctx) noexcept {
    auto* self = static_cast<ThingsLinkWiFiClear*>(ctx);
    if (self != nullptr) {
      (void)self->handlePropertySet(event);
    }
  }

  static void onDelayedResetThunk(void* ctx) noexcept {
    auto* self = static_cast<ThingsLinkWiFiClear*>(ctx);
    if (self != nullptr) {
      self->executeResetNow();
    }
  }

  void executeResetNow() noexcept {
    pending_ = false;
    (void)wifiManager_.resetSettings();
    if (afterClearCb_ != nullptr) {
      afterClearCb_(ctx_);
    }
  }

  static bool isWs(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
  }

  static void skipWs(std::string_view sv, std::size_t& pos) noexcept {
    while (pos < sv.size() && isWs(sv[pos])) {
      ++pos;
    }
  }

  static int hexDigit(char c) noexcept {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
      return 10 + (c - 'A');
    }
    return -1;
  }

  static bool skipString(std::string_view sv, std::size_t& pos) noexcept {
    if (pos >= sv.size() || sv[pos] != '"') {
      return false;
    }
    ++pos;
    while (pos < sv.size()) {
      const char c = sv[pos++];
      if (c == '\\') {
        if (pos >= sv.size()) {
          return false;
        }
        ++pos;
      } else if (c == '"') {
        return true;
      }
    }
    return false;
  }

  static bool skipValue(std::string_view sv, std::size_t& pos) noexcept {
    skipWs(sv, pos);
    if (pos >= sv.size()) {
      return false;
    }
    const char c = sv[pos];
    if (c == '"') {
      return skipString(sv, pos);
    }
    if (c == '{' || c == '[') {
      std::size_t depth = 0;
      while (pos < sv.size()) {
        const char ch = sv[pos];
        if (ch == '"') {
          if (!skipString(sv, pos)) {
            return false;
          }
          continue;
        }
        if (ch == '{' || ch == '[') {
          ++depth;
        } else if (ch == '}' || ch == ']') {
          if (depth == 0U) {
            return false;
          }
          --depth;
          if (depth == 0U) {
            ++pos;
            return true;
          }
        }
        ++pos;
      }
      return false;
    }
    while (pos < sv.size()) {
      const char ch = sv[pos];
      if (ch == ',' || ch == '}' || ch == ']' || isWs(ch)) {
        break;
      }
      ++pos;
    }
    return true;
  }

  static bool jsonKeyEqualsAscii(std::string_view rawToken, std::string_view expected) noexcept {
    if (rawToken.size() < 2U || rawToken.front() != '"' || rawToken.back() != '"') {
      return false;
    }
    std::size_t i = 1U;
    const std::size_t end = rawToken.size() - 1U;
    std::size_t matched = 0U;
    while (i < end) {
      std::uint32_t cp = 0;
      const char c = rawToken[i++];
      if (c != '\\') {
        cp = static_cast<unsigned char>(c);
      } else {
        if (i >= end) {
          return false;
        }
        const char esc = rawToken[i++];
        if (esc == 'u') {
          if (i + 4U > end) {
            return false;
          }
          for (std::size_t k = 0; k < 4U; ++k) {
            const int d = hexDigit(rawToken[i++]);
            if (d < 0) {
              return false;
            }
            cp = (cp << 4) | static_cast<std::uint32_t>(d);
          }
        } else if (esc == '"' || esc == '\\' || esc == '/') {
          cp = static_cast<unsigned char>(esc);
        } else {
          return false;
        }
      }
      if (matched >= expected.size() || cp != static_cast<unsigned char>(expected[matched])) {
        return false;
      }
      ++matched;
    }
    return matched == expected.size();
  }

  ThingsLinkMQTT& client_;
  ThingsLinkWiFiManager& wifiManager_;
  ResetActionCallback afterClearCb_{nullptr};
  void* ctx_{nullptr};
  std::uint64_t delayMs_{kDefaultDelayMs};
  bool pending_{false};
};

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_WIFI_CLEAR_H
