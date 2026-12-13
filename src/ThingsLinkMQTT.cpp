#include "ThingsLinkMQTT.h"

#include <cstring>
#include <limits>

#if defined(ARDUINO_ARCH_ESP32)
#include <WiFi.h>
#include <esp_random.h>
#include <esp_timer.h>
#if __has_include(<esp_mac.h>)
#include <esp_mac.h>
#else
#include <esp_system.h>
#endif
#elif defined(ARDUINO_ARCH_ESP8266)
#include <Arduino.h>
#include <ESP8266WiFi.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define THINGSLINK_MQTT_NOINLINE __attribute__((noinline))
#else
#define THINGSLINK_MQTT_NOINLINE
#endif

namespace thingslink::esp {
namespace {

bool isValidHost(const char* host) noexcept {
  if (host == nullptr) {
    return false;
  }
  const std::size_t len = std::strlen(host);
  if (len == 0 || len > kMaxHostBytes) {
    return false;
  }
  for (std::size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(host[i]);
    if (c <= 0x20U || c >= 0x7FU || c == '/' || c == ':') {
      return false;
    }
  }
  return true;
}

std::uint64_t mqttBaseBackoffMs(std::uint32_t failCount) noexcept {
  switch (failCount) {
    case 0U:
      return 1000ULL;
    case 1U:
      return 2000ULL;
    case 2U:
      return 4000ULL;
    case 3U:
      return 8000ULL;
    case 4U:
      return 16000ULL;
    default:
      return 32000ULL;
  }
}

bool hasAsciiControlChar(std::string_view sv) noexcept {
  for (char ch : sv) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20U || c == 0x7FU) {
      return true;
    }
  }
  return false;
}

THINGSLINK_MQTT_NOINLINE Error validateApiUrlForProvisioning(std::string_view url,
                                                             bool allowPlaintextHttp) noexcept {
  ParsedHttpEndpoint ep{};
  return parseApiBaseUrl(url, allowPlaintextHttp, ep);
}

bool matchDataDownlinkTopic(const RoutingIdentity& routing,
                            std::string_view topic,
                            std::string_view& outSuffix) noexcept {
  const std::size_t projLen = routing.projectCode.size();
  const std::size_t devLen = routing.deviceKey.size();
  // Prefix: tc/v1/{projectCode}/{deviceKey}/down/data/
  const std::size_t prefixLen = 6 + projLen + 1 + devLen + 11;
  if (topic.size() <= prefixLen) {
    return false;
  }
  if (topic.substr(0, 6) != "tc/v1/" ||
      topic.substr(6, projLen) != routing.projectCode ||
      topic[6 + projLen] != '/' ||
      topic.substr(7 + projLen, devLen) != routing.deviceKey ||
      topic.substr(7 + projLen + devLen, 11) != "/down/data/") {
    return false;
  }
  outSuffix = topic.substr(prefixLen);
  return !outSuffix.empty();
}

}  // namespace

#if defined(ARDUINO_ARCH_ESP32)

IHttpTransport* defaultEsp32HttpTransport() noexcept {
  static Esp32HttpTransport instance{};
  return &instance;
}

PlatformHooks defaultEsp32PlatformHooks() noexcept {
  PlatformHooks hooks{};
  hooks.monotonicMs = [](void*) noexcept -> std::uint64_t {
    const std::int64_t us = esp_timer_get_time();
    return us > 0 ? static_cast<std::uint64_t>(us) / 1000ULL : 0ULL;
  };
  hooks.fillRandom = [](std::uint8_t* buf, std::size_t len, void*) noexcept -> bool {
    if (buf == nullptr && len > 0) {
      return false;
    }
    if (len > 0) {
      esp_fill_random(buf, len);
    }
    return true;
  };
  hooks.wifiIsConnected = [](void*) noexcept -> bool {
    return WiFi.status() == WL_CONNECTED;
  };
  hooks.wifiConnect = [](const char* ssid, const char* pass, void*) noexcept {
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, pass);
  };
  hooks.wifiDisconnect = [](void*) noexcept {
    WiFi.disconnect(false);
  };
  hooks.log = [](LogLevel, const char* msg, void*) noexcept {
    if (msg != nullptr) {
      Serial.println(msg);
    }
  };
  hooks.deriveDeviceKey = [](char* outBuf, std::size_t outCap, void*) noexcept -> bool {
    std::uint8_t mac[6]{};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
      return false;
    }
    return deriveDeviceKeyFromMac(mac, "esp32_", outBuf, outCap) == Error::Ok;
  };
  hooks.ctx = nullptr;
  return hooks;
}

#elif defined(ARDUINO_ARCH_ESP8266)

PlatformHooks defaultEsp8266PlatformHooks() noexcept {
  PlatformHooks hooks{};
  hooks.monotonicMs = [](void*) noexcept -> std::uint64_t {
    static std::uint32_t lastMs32 = 0U;
    static std::uint64_t highMs64 = 0ULL;
    const std::uint32_t cur = static_cast<std::uint32_t>(millis());
    if (cur < lastMs32) {
      highMs64 += 0x100000000ULL;
    }
    lastMs32 = cur;
    return highMs64 + static_cast<std::uint64_t>(cur);
  };
  hooks.fillRandom = [](std::uint8_t* buf, std::size_t len, void*) noexcept -> bool {
    if (buf == nullptr && len > 0U) {
      return false;
    }
    std::size_t offset = 0U;
    while (offset < len) {
      const std::uint32_t r = ESP.random();
      for (int i = 0; i < 4 && offset < len; ++i) {
        buf[offset++] = static_cast<std::uint8_t>((r >> (i * 8)) & 0xFFU);
      }
    }
    return true;
  };
  hooks.wifiIsConnected = [](void*) noexcept -> bool {
    return WiFi.status() == WL_CONNECTED;
  };
  hooks.wifiConnect = [](const char* ssid, const char* pass, void*) noexcept {
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, pass);
  };
  hooks.wifiDisconnect = [](void*) noexcept {
    WiFi.disconnect(false);
  };
  hooks.log = [](LogLevel, const char* msg, void*) noexcept {
    if (msg != nullptr) {
      Serial.println(msg);
    }
  };
  hooks.deriveDeviceKey = [](char* outBuf, std::size_t outCap, void*) noexcept -> bool {
    std::uint8_t mac[6]{};
    WiFi.macAddress(mac);
    return deriveDeviceKeyFromMac(mac, "esp8266_", outBuf, outCap) == Error::Ok;
  };
  hooks.ctx = nullptr;
  return hooks;
}

#endif

ThingsLinkMQTT::ThingsLinkMQTT(const char* mqttHost,
                               const char* accessToken,
                               const char* projectKey,
                               const char* deviceKey,
                               std::uint16_t mqttPort) noexcept {
#if defined(ARDUINO_ARCH_ESP32)
  transport_ = &ownedTransport_;
  storage_ = &ownedNvsStorage_;
  hooks_ = defaultEsp32PlatformHooks();
#elif defined(ARDUINO_ARCH_ESP8266)
  transport_ = &ownedTransport_;
  httpTransport_ = &ownedHttpTransport_;
  storage_ = &ownedStorage_;
  hooks_ = defaultEsp8266PlatformHooks();
#endif
  const Error err = configureV2Credentials(mqttHost, accessToken, projectKey, deviceKey, mqttPort);
  if (err != Error::Ok) {
    lastError_ = err;
  }
}

ThingsLinkMQTT::ThingsLinkMQTT(ProjectCertificateFactoryTag,
                               const char* mqttHost,
                               const char* apiBaseUrl,
                               const char* projectKey,
                               const char* deviceKey,
                               const char* typeKey,
                               const char* productIdentifier,
                               std::uint16_t mqttPort) noexcept {
#if defined(ARDUINO_ARCH_ESP32)
  transport_ = &ownedTransport_;
  storage_ = &ownedNvsStorage_;
  hooks_ = defaultEsp32PlatformHooks();
#elif defined(ARDUINO_ARCH_ESP8266)
  transport_ = &ownedTransport_;
  httpTransport_ = &ownedHttpTransport_;
  storage_ = &ownedStorage_;
  hooks_ = defaultEsp8266PlatformHooks();
#endif
  const Error err = configureProjectCertificate(mqttHost, apiBaseUrl, projectKey, deviceKey,
                                                typeKey, productIdentifier, mqttPort);
  if (err != Error::Ok) {
    lastError_ = err;
  }
}

ThingsLinkMQTT::ThingsLinkMQTT(ProductSecretFactoryTag,
                               const char* mqttHost,
                               const char* apiBaseUrl,
                               const char* projectCode,
                               const char* productKeyOrIdentifier,
                               const char* productSecret,
                               bool useProductIdentifier,
                               const char* deviceKey,
                               std::uint16_t mqttPort) noexcept {
#if defined(ARDUINO_ARCH_ESP32)
  transport_ = &ownedTransport_;
  storage_ = &ownedNvsStorage_;
  hooks_ = defaultEsp32PlatformHooks();
#elif defined(ARDUINO_ARCH_ESP8266)
  transport_ = &ownedTransport_;
  httpTransport_ = &ownedHttpTransport_;
  storage_ = &ownedStorage_;
  hooks_ = defaultEsp8266PlatformHooks();
#endif
  const Error err = configureProductSecret(mqttHost, apiBaseUrl, projectCode,
                                           productKeyOrIdentifier, productSecret,
                                           useProductIdentifier, deviceKey, mqttPort);
  if (err != Error::Ok) {
    lastError_ = err;
  }
}

ThingsLinkMQTT::ThingsLinkMQTT(IMqttTransport* transport, const PlatformHooks& hooks) noexcept
    : transport_(transport), hooks_(hooks) {}

ThingsLinkMQTT::~ThingsLinkMQTT() noexcept {
  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  clearCredentials();
  secureZero(wifiSsid_, sizeof(wifiSsid_));
  secureZero(wifiPass_, sizeof(wifiPass_));
  scratchCreds_.clear();
  scratchCertResult_.clear();
  scratchRegResult_.clear();
  txBuf_.clear();
  rxBuf_.clear();
}

void ThingsLinkMQTT::setTransport(IMqttTransport* transport) noexcept {
  if (transport_ != nullptr && transport_ != transport) {
    transport_->disconnect();
    mqttConnected_ = false;
    resetCoreSubscriptions();
    timeSync_.onDisconnect();
    if (credentialsValid_ &&
        (state_ == ConnectionState::MqttConnecting ||
         state_ == ConnectionState::Subscribing ||
         state_ == ConnectionState::TimeSyncing ||
         state_ == ConnectionState::Ready)) {
      state_ = ConnectionState::Idle;
    }
  }
  transport_ = transport;
}

Error ThingsLinkMQTT::setTransportMode(TransportMode mode,
                                       std::string_view websocketPath) noexcept {
  if (mode != TransportMode::MqttTls && mode != TransportMode::MqttWss) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
#if defined(ARDUINO_ARCH_ESP8266)
  (void)websocketPath;
  if (mode == TransportMode::MqttWss) {
    lastError_ = Error::Unsupported;
    return lastError_;
  }
  lastError_ = Error::Ok;
  return Error::Ok;
#else
  if (mode == TransportMode::MqttWss) {
    const std::string_view effectivePath =
        websocketPath.empty() ? std::string_view(kDefaultMqttWssPath) : websocketPath;
    if (effectivePath.size() > kMaxWebsocketPathBytes) {
      lastError_ = Error::TooLarge;
      return lastError_;
    }
    if (!isValidMqttWebsocketPath(effectivePath)) {
      lastError_ = Error::InvalidArgument;
      return lastError_;
    }
    const bool changed = (transportMode_ != TransportMode::MqttWss) ||
                         (std::string_view(mqttWsPath_) != effectivePath);
    transportMode_ = TransportMode::MqttWss;
    std::memcpy(mqttWsPath_, effectivePath.data(), effectivePath.size());
    mqttWsPath_[effectivePath.size()] = '\0';
    if (changed) {
      const bool wasConnected = mqttConnected_;
      if (transport_ != nullptr &&
          (mqttConnected_ || state_ == ConnectionState::MqttConnecting ||
           state_ == ConnectionState::Subscribing || state_ == ConnectionState::TimeSyncing ||
           state_ == ConnectionState::Ready)) {
        transport_->disconnect();
      }
      mqttConnected_ = false;
      resetCoreSubscriptions();
      timeSync_.onDisconnect();
      mqttFailCount_ = 0;
      nextMqttAttemptMs_ = 0;
      stateEnteredMs_ = 0;
      if (credentialsValid_ && state_ != ConnectionState::Uninitialized &&
          state_ != ConnectionState::Disconnected) {
        state_ = ConnectionState::Idle;
      }
      if (wasConnected && disconnectCb_ != nullptr) {
        disconnectCb_(disconnectCtx_);
      }
    }
    lastError_ = Error::Ok;
    logDebug(LogLevel::Info, "mqtt: transport mode set to wss");
    return Error::Ok;
  }

  const bool changed = (transportMode_ != TransportMode::MqttTls);
  transportMode_ = TransportMode::MqttTls;
  mqttWsPath_[0] = '\0';
  if (changed) {
    const bool wasConnected = mqttConnected_;
    if (transport_ != nullptr &&
        (mqttConnected_ || state_ == ConnectionState::MqttConnecting ||
         state_ == ConnectionState::Subscribing || state_ == ConnectionState::TimeSyncing ||
         state_ == ConnectionState::Ready)) {
      transport_->disconnect();
    }
    mqttConnected_ = false;
    resetCoreSubscriptions();
    timeSync_.onDisconnect();
    mqttFailCount_ = 0;
    nextMqttAttemptMs_ = 0;
    stateEnteredMs_ = 0;
    if (credentialsValid_ && state_ != ConnectionState::Uninitialized &&
        state_ != ConnectionState::Disconnected) {
      state_ = ConnectionState::Idle;
    }
    if (wasConnected && disconnectCb_ != nullptr) {
      disconnectCb_(disconnectCtx_);
    }
  }
  lastError_ = Error::Ok;
  logDebug(LogLevel::Info, "mqtt: transport mode set to mqtts");
  return Error::Ok;
#endif
}

Error ThingsLinkMQTT::configureMqttWssEndpoint(std::string_view wssUri) noexcept {
#if defined(ARDUINO_ARCH_ESP8266)
  (void)wssUri;
  lastError_ = Error::Unsupported;
  return lastError_;
#else
  ParsedMqttWssEndpoint ep{};
  const Error parseErr = parseMqttWssUri(wssUri, ep);
  if (parseErr != Error::Ok) {
    lastError_ = parseErr;
    return parseErr;
  }

  const bool endpointChanged = (std::string_view(mqttHost_) != std::string_view(ep.host)) ||
                               (mqttPort_ != ep.port) ||
                               (transportMode_ != TransportMode::MqttWss) ||
                               (std::string_view(mqttWsPath_) != std::string_view(ep.path));

  std::memcpy(mqttHost_, ep.host, std::strlen(ep.host) + 1);
  mqttPort_ = ep.port;
  transportMode_ = TransportMode::MqttWss;
  std::memcpy(mqttWsPath_, ep.path, std::strlen(ep.path) + 1);

  if (endpointChanged) {
    const bool wasConnected = mqttConnected_;
    if (transport_ != nullptr &&
        (mqttConnected_ || state_ == ConnectionState::MqttConnecting ||
         state_ == ConnectionState::Subscribing || state_ == ConnectionState::TimeSyncing ||
         state_ == ConnectionState::Ready)) {
      transport_->disconnect();
    }
    mqttConnected_ = false;
    resetCoreSubscriptions();
    timeSync_.reset();
    mqttFailCount_ = 0;
    nextMqttAttemptMs_ = 0;
    stateEnteredMs_ = 0;
    if (credentialsValid_ && state_ != ConnectionState::Uninitialized &&
        state_ != ConnectionState::Disconnected) {
      state_ = ConnectionState::Idle;
    }
    if (wasConnected && disconnectCb_ != nullptr) {
      disconnectCb_(disconnectCtx_);
    }
  }

  lastError_ = Error::Ok;
  logDebug(LogLevel::Info, "mqtt: wss endpoint configured");
  return Error::Ok;
#endif
}

void ThingsLinkMQTT::setHttpTransport(IHttpTransport* http) noexcept {
  httpTransport_ = http;
  certClient_.setTransport(http);
}

void ThingsLinkMQTT::setCredentialStorage(ICredentialStorage* storage) noexcept {
  storage_ = storage;
  storageRestoreChecked_ = false;
}

void ThingsLinkMQTT::setCredentialStorage(CallbackCredentialStorage::LoadFn loadFn,
                                          CallbackCredentialStorage::SaveFn saveFn,
                                          CallbackCredentialStorage::ClearFn clearFn,
                                          void* ctx) noexcept {
  callbackStorage_.setCallbacks(loadFn, saveFn, clearFn, ctx);
  storage_ = callbackStorage_.isConfigured() ? &callbackStorage_ : nullptr;
  storageRestoreChecked_ = false;
}

void ThingsLinkMQTT::setPlatformHooks(const PlatformHooks& hooks) noexcept {
  hooks_ = hooks;
}

void ThingsLinkMQTT::setCACert(const char* pem) noexcept {
  caCertPem_ = pem;
  certClient_.setCACert(pem);
}

void ThingsLinkMQTT::allowInsecureDevelopment(bool allowInsecureTls,
                                              bool allowPlaintextTcp) noexcept {
  allowInsecureTls_ = allowInsecureTls;
  allowPlaintextTcp_ = allowPlaintextTcp;
  certClient_.allowInsecureDevelopment(allowInsecureTls, allowPlaintextTcp);
}

Error ThingsLinkMQTT::setWifiCredentials(const char* ssid, const char* password) noexcept {
  if (ssid == nullptr) {
    return Error::InvalidArgument;
  }
  const std::size_t ssidLen = std::strlen(ssid);
  const std::size_t passLen = (password != nullptr) ? std::strlen(password) : 0U;
  if (ssidLen == 0 || ssidLen > kMaxWifiSsidBytes || passLen > kMaxWifiPasswordBytes) {
    return Error::InvalidArgument;
  }
  secureZero(wifiSsid_, sizeof(wifiSsid_));
  secureZero(wifiPass_, sizeof(wifiPass_));
  std::memcpy(wifiSsid_, ssid, ssidLen);
  wifiSsid_[ssidLen] = '\0';
  if (passLen > 0) {
    std::memcpy(wifiPass_, password, passLen);
    wifiPass_[passLen] = '\0';
  }
  externalWifi_ = false;
  wifiRetry_.reset();
  return Error::Ok;
}

void ThingsLinkMQTT::setExternalWiFiManagement(bool external) noexcept {
  externalWifi_ = external;
}

void ThingsLinkMQTT::enableDebuggingMessages(bool enabled) noexcept {
  debugEnabled_ = enabled;
}

void ThingsLinkMQTT::clearProvisioningConfig() noexcept {
  provisioningMode_ = ProvisioningMode::None;
  provisionStepFn_ = nullptr;
  storageRestoreFn_ = nullptr;
  credentialsRestoredFromStorage_ = false;
  storageRestoreChecked_ = false;
  provFailCount_ = 0;
  nextProvisionAttemptMs_ = 0;
  provDeviceKeyExplicit_ = false;
  provUseProductId_ = false;
  std::memset(provApiBaseUrl_, 0, sizeof(provApiBaseUrl_));
  std::memset(provProjectCode_, 0, sizeof(provProjectCode_));
  std::memset(provDeviceKey_, 0, sizeof(provDeviceKey_));
  std::memset(provTypeKey_, 0, sizeof(provTypeKey_));
  std::memset(provProductIdentifier_, 0, sizeof(provProductIdentifier_));
  std::memset(provProductKey_, 0, sizeof(provProductKey_));
  secureZero(provProjectKey_, sizeof(provProjectKey_));
  secureZero(provProductSecret_, sizeof(provProductSecret_));
  scratchCreds_.clear();
  scratchCertResult_.clear();
  scratchRegResult_.clear();
}

Error ThingsLinkMQTT::applyV2CredentialsInternal(const char* mqttHost,
                                                 const char* accessToken,
                                                 const char* projectKey,
                                                 const char* deviceKey,
                                                 std::uint16_t mqttPort) noexcept {
  if (!isValidHost(mqttHost) || mqttPort == 0U) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  if (accessToken == nullptr || projectKey == nullptr || deviceKey == nullptr) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  const std::string_view tokenView(accessToken);
  const std::string_view projKeyView(projectKey);
  const std::string_view devView(deviceKey);

  if (!isValidAccessToken(tokenView)) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  char parsedProj[65]{};
  const Error pkErr = parseProjectKey(projKeyView, parsedProj, sizeof(parsedProj));
  if (pkErr != Error::Ok) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  if (!isValidIdentifier(devView)) {
    lastError_ = Error::InvalidIdentity;
    return lastError_;
  }

  char nextClientId[kMaxClientIdBytes + 1]{};
  const Error cidErr =
      buildClientId(RoutingIdentity{parsedProj, devView}, nextClientId, sizeof(nextClientId));
  if (cidErr != Error::Ok) {
    lastError_ = cidErr;
    return lastError_;
  }

  const bool identityChanged =
      (std::string_view(projectCode_) != std::string_view(parsedProj)) ||
      (std::string_view(deviceKey_) != devView);
  const bool endpointChanged =
      (std::string_view(mqttHost_) != std::string_view(mqttHost)) ||
      (mqttPort_ != mqttPort);

  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  mqttConnected_ = false;
  resetCoreSubscriptions();
  if (identityChanged) {
    clearDedupRing();
    secureZero(bootId_, sizeof(bootId_));
    bootIdInitialized_ = false;
    logSequence_ = 0;
    timeSync_.reset();
  } else if (endpointChanged) {
    timeSync_.reset();
  } else {
    timeSync_.onDisconnect();
  }

  secureZero(accessToken_, sizeof(accessToken_));
  secureZero(projectKey_, sizeof(projectKey_));
  secureZero(legacyUser_, sizeof(legacyUser_));

  if (mqttHost != mqttHost_) {
    const std::size_t hostLen = std::strlen(mqttHost);
    std::memcpy(mqttHost_, mqttHost, hostLen + 1);
  }
  mqttPort_ = mqttPort;

  const std::size_t projLen = std::strlen(parsedProj);
  std::memcpy(projectCode_, parsedProj, projLen + 1);
  std::memcpy(deviceKey_, devView.data(), devView.size());
  deviceKey_[devView.size()] = '\0';
  std::memcpy(clientId_, nextClientId, std::strlen(nextClientId) + 1);

  std::memcpy(accessToken_, tokenView.data(), tokenView.size());
  accessToken_[tokenView.size()] = '\0';
  std::memcpy(projectKey_, projKeyView.data(), projKeyView.size());
  projectKey_[projKeyView.size()] = '\0';

  authMode_ = AuthMode::V2;
  credentialsValid_ = true;
  credentialsRestoredFromStorage_ = false;
  mqttFailCount_ = 0;
  nextMqttAttemptMs_ = 0;
  stateEnteredMs_ = 0;
  lastError_ = Error::Ok;
  state_ = ConnectionState::Idle;
  logDebug(LogLevel::Info, "mqtt: v2 credentials configured");
  return Error::Ok;
}

Error ThingsLinkMQTT::configureV2Credentials(const char* mqttHost,
                                             const char* accessToken,
                                             const char* projectKey,
                                             const char* deviceKey,
                                             std::uint16_t mqttPort) noexcept {
  const Error err = applyV2CredentialsInternal(mqttHost, accessToken, projectKey, deviceKey, mqttPort);
  if (err == Error::Ok) {
    clearProvisioningConfig();
    provisioningMode_ = ProvisioningMode::DirectV2;
  }
  return err;
}

Error ThingsLinkMQTT::applyLegacyCredentialsInternal(const char* mqttHost,
                                                     const char* projectCode,
                                                     const char* deviceKey,
                                                     const char* accessToken,
                                                     std::uint16_t mqttPort) noexcept {
  if (!isValidHost(mqttHost) || mqttPort == 0U) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  if (projectCode == nullptr || deviceKey == nullptr || accessToken == nullptr) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  const std::string_view projView(projectCode);
  const std::string_view devView(deviceKey);
  const std::string_view tokenView(accessToken);

  if (!isValidIdentifier(projView) || !isValidIdentifier(devView)) {
    lastError_ = Error::InvalidIdentity;
    return lastError_;
  }
  if (!isValidAccessToken(tokenView)) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  char nextClientId[kMaxClientIdBytes + 1]{};
  const Error cidErr =
      buildClientId(RoutingIdentity{projView, devView}, nextClientId, sizeof(nextClientId));
  if (cidErr != Error::Ok) {
    lastError_ = cidErr;
    return lastError_;
  }
  if (projView.size() + 1 + devView.size() >= sizeof(legacyUser_)) {
    lastError_ = Error::TooLarge;
    return lastError_;
  }

  const bool identityChanged =
      (std::string_view(projectCode_) != projView) ||
      (std::string_view(deviceKey_) != devView);
  const bool endpointChanged =
      (std::string_view(mqttHost_) != std::string_view(mqttHost)) ||
      (mqttPort_ != mqttPort);

  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  mqttConnected_ = false;
  resetCoreSubscriptions();
  if (identityChanged) {
    clearDedupRing();
    secureZero(bootId_, sizeof(bootId_));
    bootIdInitialized_ = false;
    logSequence_ = 0;
    timeSync_.reset();
  } else if (endpointChanged) {
    timeSync_.reset();
  } else {
    timeSync_.onDisconnect();
  }

  secureZero(accessToken_, sizeof(accessToken_));
  secureZero(projectKey_, sizeof(projectKey_));
  secureZero(legacyUser_, sizeof(legacyUser_));

  if (mqttHost != mqttHost_) {
    std::memcpy(mqttHost_, mqttHost, std::strlen(mqttHost) + 1);
  }
  mqttPort_ = mqttPort;
  std::memcpy(projectCode_, projView.data(), projView.size());
  projectCode_[projView.size()] = '\0';
  std::memcpy(deviceKey_, devView.data(), devView.size());
  deviceKey_[devView.size()] = '\0';
  std::memcpy(clientId_, nextClientId, std::strlen(nextClientId) + 1);

  std::memcpy(legacyUser_, projView.data(), projView.size());
  legacyUser_[projView.size()] = '/';
  std::memcpy(legacyUser_ + projView.size() + 1, devView.data(), devView.size());
  legacyUser_[projView.size() + 1 + devView.size()] = '\0';

  std::memcpy(accessToken_, tokenView.data(), tokenView.size());
  accessToken_[tokenView.size()] = '\0';

  authMode_ = AuthMode::Legacy;
  credentialsValid_ = true;
  credentialsRestoredFromStorage_ = false;
  mqttFailCount_ = 0;
  nextMqttAttemptMs_ = 0;
  stateEnteredMs_ = 0;
  lastError_ = Error::Ok;
  state_ = ConnectionState::Idle;
  logDebug(LogLevel::Info, "mqtt: legacy credentials configured");
  return Error::Ok;
}

Error ThingsLinkMQTT::configureLegacyCredentials(const char* mqttHost,
                                                 const char* projectCode,
                                                 const char* deviceKey,
                                                 const char* accessToken,
                                                 std::uint16_t mqttPort) noexcept {
  const Error err =
      applyLegacyCredentialsInternal(mqttHost, projectCode, deviceKey, accessToken, mqttPort);
  if (err == Error::Ok) {
    clearProvisioningConfig();
    provisioningMode_ = ProvisioningMode::DirectLegacy;
  }
  return err;
}

Error ThingsLinkMQTT::configureProjectCertificate(const char* mqttHost,
                                                  const char* apiBaseUrl,
                                                  const char* projectKey,
                                                  const char* deviceKey,
                                                  const char* typeKey,
                                                  const char* productIdentifier,
                                                  std::uint16_t mqttPort) noexcept {
  if (!isValidHost(mqttHost) || mqttPort == 0U || apiBaseUrl == nullptr) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  const std::string_view apiView(apiBaseUrl);
  const Error urlErr = validateApiUrlForProvisioning(apiView, true);
  if (urlErr != Error::Ok) {
    lastError_ = urlErr;
    return lastError_;
  }
  if (projectKey == nullptr) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  const std::string_view pkView(projectKey);
  char parsedProj[65]{};
  if (parseProjectKey(pkView, parsedProj, sizeof(parsedProj)) != Error::Ok) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }

  const std::string_view typeView = (typeKey != nullptr) ? std::string_view(typeKey) : std::string_view{};
  const std::string_view pidView =
      (productIdentifier != nullptr) ? std::string_view(productIdentifier) : std::string_view{};
  if (!typeView.empty() && !pidView.empty()) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  if (!typeView.empty() && !isValidIdentifier(typeView)) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  if (!pidView.empty() && !isValidProductIdentifier(pidView)) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }

  const std::string_view devView = (deviceKey != nullptr) ? std::string_view(deviceKey) : std::string_view{};
  char resolvedDev[65]{};
  bool explicitDev = false;
  if (!devView.empty()) {
    if (!isValidIdentifier(devView)) {
      lastError_ = Error::InvalidIdentity;
      return lastError_;
    }
    std::memcpy(resolvedDev, devView.data(), devView.size());
    resolvedDev[devView.size()] = '\0';
    explicitDev = true;
  } else if (hooks_.deriveDeviceKey != nullptr) {
    if (!hooks_.deriveDeviceKey(resolvedDev, sizeof(resolvedDev), hooks_.ctx) ||
        !isValidIdentifier(std::string_view(resolvedDev))) {
      lastError_ = Error::InvalidIdentity;
      return lastError_;
    }
  }

  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  mqttConnected_ = false;
  credentialsValid_ = false;
  authMode_ = AuthMode::None;
  resetCoreSubscriptions();
  clearDedupRing();
  secureZero(bootId_, sizeof(bootId_));
  bootIdInitialized_ = false;
  logSequence_ = 0;
  timeSync_.reset();
  secureZero(accessToken_, sizeof(accessToken_));
  secureZero(projectKey_, sizeof(projectKey_));
  secureZero(legacyUser_, sizeof(legacyUser_));
  std::memset(projectCode_, 0, sizeof(projectCode_));
  std::memset(deviceKey_, 0, sizeof(deviceKey_));
  std::memset(clientId_, 0, sizeof(clientId_));

  clearProvisioningConfig();

  if (mqttHost != mqttHost_) {
    std::memcpy(mqttHost_, mqttHost, std::strlen(mqttHost) + 1);
  }
  mqttPort_ = mqttPort;
  std::memcpy(provApiBaseUrl_, apiView.data(), apiView.size());
  provApiBaseUrl_[apiView.size()] = '\0';
  std::memcpy(provProjectCode_, parsedProj, std::strlen(parsedProj) + 1);
  std::memcpy(provProjectKey_, pkView.data(), pkView.size());
  provProjectKey_[pkView.size()] = '\0';
  if (resolvedDev[0] != '\0') {
    std::memcpy(provDeviceKey_, resolvedDev, std::strlen(resolvedDev) + 1);
  }
  provDeviceKeyExplicit_ = explicitDev;
  if (!typeView.empty()) {
    std::memcpy(provTypeKey_, typeView.data(), typeView.size());
    provTypeKey_[typeView.size()] = '\0';
  }
  if (!pidView.empty()) {
    std::memcpy(provProductIdentifier_, pidView.data(), pidView.size());
    provProductIdentifier_[pidView.size()] = '\0';
  }

  provisioningMode_ = ProvisioningMode::ProjectCertificate;
  provisionStepFn_ = &ThingsLinkMQTT::driveHttpProvisioningThunk;
  storageRestoreFn_ = &ThingsLinkMQTT::tryRestoreCredentialsThunk;
#if defined(ARDUINO_ARCH_ESP32)
  if (httpTransport_ == nullptr) {
    httpTransport_ = defaultEsp32HttpTransport();
  }
#endif
  mqttFailCount_ = 0;
  nextMqttAttemptMs_ = 0;
  stateEnteredMs_ = 0;
  state_ = ConnectionState::ProvisioningCredentials;
  lastError_ = Error::Ok;
  logDebug(LogLevel::Info, "prov: project certificate mode configured");
  return Error::Ok;
}

Error ThingsLinkMQTT::configureProductSecret(const char* mqttHost,
                                             const char* apiBaseUrl,
                                             const char* projectCode,
                                             const char* productKeyOrIdentifier,
                                             const char* productSecret,
                                             bool useProductIdentifier,
                                             const char* deviceKey,
                                             std::uint16_t mqttPort) noexcept {
  if (!isValidHost(mqttHost) || mqttPort == 0U || apiBaseUrl == nullptr ||
      productKeyOrIdentifier == nullptr) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  const std::string_view apiView(apiBaseUrl);
  const Error urlErr = validateApiUrlForProvisioning(apiView, true);
  if (urlErr != Error::Ok) {
    lastError_ = urlErr;
    return lastError_;
  }
  if (projectCode == nullptr || !isValidIdentifier(std::string_view(projectCode))) {
    lastError_ = Error::InvalidIdentity;
    return lastError_;
  }
  const std::string_view projView(projectCode);
  const std::string_view prodView(productKeyOrIdentifier);
  if (useProductIdentifier) {
    if (!isValidProductIdentifier(prodView)) {
      lastError_ = Error::InvalidArgument;
      return lastError_;
    }
  } else {
    if (!isValidIdentifier(prodView)) {
      lastError_ = Error::InvalidArgument;
      return lastError_;
    }
  }
  if (productSecret == nullptr || !isValidProductSecret(std::string_view(productSecret))) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  const std::string_view secretView(productSecret);

  const std::string_view devView = (deviceKey != nullptr) ? std::string_view(deviceKey) : std::string_view{};
  char resolvedDev[65]{};
  bool explicitDev = false;
  if (!devView.empty()) {
    if (!isValidIdentifier(devView)) {
      lastError_ = Error::InvalidIdentity;
      return lastError_;
    }
    std::memcpy(resolvedDev, devView.data(), devView.size());
    resolvedDev[devView.size()] = '\0';
    explicitDev = true;
  } else if (hooks_.deriveDeviceKey != nullptr) {
    if (!hooks_.deriveDeviceKey(resolvedDev, sizeof(resolvedDev), hooks_.ctx) ||
        !isValidIdentifier(std::string_view(resolvedDev))) {
      lastError_ = Error::InvalidIdentity;
      return lastError_;
    }
  }

  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  mqttConnected_ = false;
  credentialsValid_ = false;
  authMode_ = AuthMode::None;
  resetCoreSubscriptions();
  clearDedupRing();
  secureZero(bootId_, sizeof(bootId_));
  bootIdInitialized_ = false;
  logSequence_ = 0;
  timeSync_.reset();
  secureZero(accessToken_, sizeof(accessToken_));
  secureZero(projectKey_, sizeof(projectKey_));
  secureZero(legacyUser_, sizeof(legacyUser_));
  std::memset(projectCode_, 0, sizeof(projectCode_));
  std::memset(deviceKey_, 0, sizeof(deviceKey_));
  std::memset(clientId_, 0, sizeof(clientId_));

  clearProvisioningConfig();

  if (mqttHost != mqttHost_) {
    std::memcpy(mqttHost_, mqttHost, std::strlen(mqttHost) + 1);
  }
  mqttPort_ = mqttPort;
  std::memcpy(provApiBaseUrl_, apiView.data(), apiView.size());
  provApiBaseUrl_[apiView.size()] = '\0';
  std::memcpy(provProjectCode_, projView.data(), projView.size());
  provProjectCode_[projView.size()] = '\0';
  if (useProductIdentifier) {
    std::memcpy(provProductIdentifier_, prodView.data(), prodView.size());
    provProductIdentifier_[prodView.size()] = '\0';
  } else {
    std::memcpy(provProductKey_, prodView.data(), prodView.size());
    provProductKey_[prodView.size()] = '\0';
  }
  std::memcpy(provProductSecret_, secretView.data(), secretView.size());
  provProductSecret_[secretView.size()] = '\0';
  provUseProductId_ = useProductIdentifier;
  if (resolvedDev[0] != '\0') {
    std::memcpy(provDeviceKey_, resolvedDev, std::strlen(resolvedDev) + 1);
  }
  provDeviceKeyExplicit_ = explicitDev;

  provisioningMode_ = ProvisioningMode::ProductSecret;
  provisionStepFn_ = &ThingsLinkMQTT::driveHttpProvisioningThunk;
  storageRestoreFn_ = &ThingsLinkMQTT::tryRestoreCredentialsThunk;
#if defined(ARDUINO_ARCH_ESP32)
  if (httpTransport_ == nullptr) {
    httpTransport_ = defaultEsp32HttpTransport();
  }
#endif
  mqttFailCount_ = 0;
  nextMqttAttemptMs_ = 0;
  stateEnteredMs_ = 0;
  state_ = ConnectionState::ProvisioningCredentials;
  lastError_ = Error::Ok;
  logDebug(LogLevel::Info, "prov: product secret mode configured");
  return Error::Ok;
}

Error ThingsLinkMQTT::updateCredentials(const char* accessToken,
                                        const char* projectKey,
                                        const char* deviceKey) noexcept {
  if (mqttHost_[0] == '\0' || mqttPort_ == 0U) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  const char* effectiveDev = (deviceKey != nullptr) ? deviceKey : deviceKey_;
  if (effectiveDev[0] == '\0') {
    lastError_ = Error::InvalidIdentity;
    return lastError_;
  }
  // Copy existing host/device into small local buffers so self-aliasing is safe.
  char hostCopy[kMaxHostBytes + 1]{};
  char devCopy[65]{};
  std::memcpy(hostCopy, mqttHost_, std::strlen(mqttHost_) + 1);
  const std::size_t devLen = std::strlen(effectiveDev);
  if (devLen > 64) {
    lastError_ = Error::InvalidIdentity;
    return lastError_;
  }
  std::memcpy(devCopy, effectiveDev, devLen + 1);
  return configureV2Credentials(hostCopy, accessToken, projectKey, devCopy, mqttPort_);
}

Error ThingsLinkMQTT::updateLegacyCredentials(const char* projectCode,
                                              const char* deviceKey,
                                              const char* accessToken) noexcept {
  if (mqttHost_[0] == '\0' || mqttPort_ == 0U) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  char hostCopy[kMaxHostBytes + 1]{};
  std::memcpy(hostCopy, mqttHost_, std::strlen(mqttHost_) + 1);
  return configureLegacyCredentials(hostCopy, projectCode, deviceKey, accessToken, mqttPort_);
}

void ThingsLinkMQTT::clearCredentials() noexcept {
  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  mqttConnected_ = false;
  credentialsValid_ = false;
  credentialsRestoredFromStorage_ = false;
  authMode_ = AuthMode::None;
  state_ = ConnectionState::Uninitialized;
  mqttFailCount_ = 0;
  nextMqttAttemptMs_ = 0;
  stateEnteredMs_ = 0;
  resetCoreSubscriptions();
  clearDedupRing();
  timeSync_.reset();
  clearProvisioningConfig();

  secureZero(accessToken_, sizeof(accessToken_));
  secureZero(projectKey_, sizeof(projectKey_));
  secureZero(legacyUser_, sizeof(legacyUser_));
  secureZero(bootId_, sizeof(bootId_));
  bootIdInitialized_ = false;
  logSequence_ = 0;

  std::memset(projectCode_, 0, sizeof(projectCode_));
  std::memset(deviceKey_, 0, sizeof(deviceKey_));
  std::memset(clientId_, 0, sizeof(clientId_));
}

Error ThingsLinkMQTT::clearStoredCredentials() noexcept {
  if (storage_ == nullptr) {
    lastError_ = Error::Unsupported;
    return lastError_;
  }
  const Error err = ThingsLinkStorage::clear(*storage_);
  storageRestoreChecked_ = false;
  lastError_ = err;
  return err;
}

// --- Callback registration ---

void ThingsLinkMQTT::onConnect(SimpleCallback cb, void* ctx) noexcept {
  connectCb_ = cb;
  connectCtx_ = ctx;
}

void ThingsLinkMQTT::onReady(SimpleCallback cb, void* ctx) noexcept {
  readyCb_ = cb;
  readyCtx_ = ctx;
}

void ThingsLinkMQTT::onDisconnect(SimpleCallback cb, void* ctx) noexcept {
  disconnectCb_ = cb;
  disconnectCtx_ = ctx;
}

void ThingsLinkMQTT::onTimeSynced(SimpleCallback cb, void* ctx) noexcept {
  timeSyncedCb_ = cb;
  timeSyncedCtx_ = ctx;
}

void ThingsLinkMQTT::onError(ErrorCallback cb, void* ctx) noexcept {
  errorCb_ = cb;
  errorCtx_ = ctx;
}

void ThingsLinkMQTT::onPropertySet(PropertySetCallback cb, void* ctx) noexcept {
  propSetCb_ = cb;
  propSetCtx_ = ctx;
}

void ThingsLinkMQTT::onCommand(CommandCallback cb, void* ctx) noexcept {
  cmdCb_ = cb;
  cmdCtx_ = ctx;
}

void ThingsLinkMQTT::onPropertyGetReply(PropertyGetReplyCallback cb, void* ctx) noexcept {
  propGetReplyCb_ = cb;
  propGetReplyCtx_ = ctx;
}

// --- Internal helpers ---

std::uint64_t ThingsLinkMQTT::getMonotonicMs() const noexcept {
  return (hooks_.monotonicMs != nullptr) ? hooks_.monotonicMs(hooks_.ctx) : 0ULL;
}

bool ThingsLinkMQTT::fillRandomBytes(std::uint8_t* buf, std::size_t len) const noexcept {
  if (hooks_.fillRandom == nullptr) {
    return false;
  }
  return hooks_.fillRandom(buf, len, hooks_.ctx);
}

void ThingsLinkMQTT::logDebug(LogLevel level, const char* msg) const noexcept {
  if (debugEnabled_ && hooks_.log != nullptr && msg != nullptr) {
    hooks_.log(level, msg, hooks_.ctx);
  }
}

void ThingsLinkMQTT::logDebugWithId(LogLevel level,
                                    const char* prefix,
                                    std::string_view token) const noexcept {
  if (!debugEnabled_ || hooks_.log == nullptr || prefix == nullptr) {
    return;
  }
  char line[128]{};
  const std::size_t pLen = std::strlen(prefix);
  if (pLen >= sizeof(line) - 1) {
    hooks_.log(level, prefix, hooks_.ctx);
    return;
  }
  std::memcpy(line, prefix, pLen);
  std::size_t copyLen = token.size();
  const std::size_t avail = sizeof(line) - 1 - pLen;
  if (copyLen > avail) {
    copyLen = avail;
  }
  if (copyLen > 0) {
    std::memcpy(line + pLen, token.data(), copyLen);
  }
  line[pLen + copyLen] = '\0';
  hooks_.log(level, line, hooks_.ctx);
}

void ThingsLinkMQTT::resetCoreSubscriptions() noexcept {
  for (std::size_t i = 0; i < kCoreSubCount; ++i) {
    coreSubPacketIds_[i] = 0;
    coreSubAcked_[i] = false;
  }
}

bool ThingsLinkMQTT::allCoreSubsAcked() const noexcept {
  for (std::size_t i = 0; i < kCoreSubCount; ++i) {
    if (!coreSubAcked_[i]) {
      return false;
    }
  }
  return true;
}

void ThingsLinkMQTT::clearDedupRing() noexcept {
  for (std::size_t i = 0; i < kDedupSlots; ++i) {
    dedupSlots_[i] = DedupSlot{};
  }
  dedupWriteCursor_ = 0;
}

ThingsLinkMQTT::DedupSlot* ThingsLinkMQTT::findDedupSlot(bool isCommand,
                                                         std::string_view requestId) noexcept {
  for (std::size_t i = 0; i < kDedupSlots; ++i) {
    DedupSlot& slot = dedupSlots_[i];
    if (slot.used && slot.isCommand == isCommand &&
        std::string_view(slot.requestId) == requestId) {
      return &slot;
    }
  }
  return nullptr;
}

ThingsLinkMQTT::DedupSlot& ThingsLinkMQTT::allocateDedupSlot(bool isCommand,
                                                             std::string_view requestId) noexcept {
  DedupSlot& slot = dedupSlots_[dedupWriteCursor_];
  dedupWriteCursor_ = (dedupWriteCursor_ + 1U) % kDedupSlots;
  slot = DedupSlot{};
  slot.used = true;
  slot.isCommand = isCommand;
  const std::size_t len = requestId.size() < 36 ? requestId.size() : 36;
  std::memcpy(slot.requestId, requestId.data(), len);
  slot.requestId[len] = '\0';
  return slot;
}

bool ThingsLinkMQTT::isWifiConnected() const noexcept {
  if (hooks_.wifiIsConnected != nullptr) {
    return hooks_.wifiIsConnected(hooks_.ctx);
  }
  return wifiSsid_[0] == '\0';
}

bool ThingsLinkMQTT::isTimeSynced() const noexcept {
  return timeSync_.isSynced(getMonotonicMs());
}

bool ThingsLinkMQTT::isReady() const noexcept {
  return state_ == ConnectionState::Ready && mqttConnected_ && isTimeSynced();
}

bool ThingsLinkMQTT::getUtcMillis(std::uint64_t& outMs) const noexcept {
  outMs = 0;
  TimeEstimate est{};
  if (!timeSync_.estimateUtc(getMonotonicMs(), est)) {
    return false;
  }
  outMs = est.midpointMs;
  return true;
}

// --- Connection lifecycle ---

void ThingsLinkMQTT::disconnect() noexcept {
  const bool wasConnected = mqttConnected_;
  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  mqttConnected_ = false;
  resetCoreSubscriptions();
  timeSync_.onDisconnect();
  state_ = ConnectionState::Disconnected;
  logDebug(LogLevel::Info, "mqtt: disconnected by caller");
  if (wasConnected && disconnectCb_ != nullptr) {
    disconnectCb_(disconnectCtx_);
  }
}

Error ThingsLinkMQTT::reconnect() noexcept {
  const bool hasDynamicProv =
      (provisioningMode_ == ProvisioningMode::ProjectCertificate ||
       provisioningMode_ == ProvisioningMode::ProductSecret);
  if (!credentialsValid_ && !hasDynamicProv) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  mqttConnected_ = false;
  resetCoreSubscriptions();
  timeSync_.onDisconnect();
  mqttFailCount_ = 0;
  nextMqttAttemptMs_ = 0;
  stateEnteredMs_ = 0;
  lastError_ = Error::Ok;
  if (credentialsValid_) {
    state_ = ConnectionState::Idle;
  } else {
    storageRestoreChecked_ = false;
    provFailCount_ = 0;
    nextProvisionAttemptMs_ = 0;
    state_ = ConnectionState::ProvisioningCredentials;
  }
  logDebug(LogLevel::Info, "mqtt: reconnect requested");
  return Error::Ok;
}

void ThingsLinkMQTT::scheduleProvisionRetry(std::uint64_t nowMs) noexcept {
  const std::uint64_t base = mqttBaseBackoffMs(provFailCount_);
  if (provFailCount_ < 5U) {
    ++provFailCount_;
  }
  std::uint64_t jitter = 0;
  std::uint8_t rndBytes[4]{};
  if (fillRandomBytes(rndBytes, sizeof(rndBytes))) {
    const std::uint32_t rnd =
        static_cast<std::uint32_t>(rndBytes[0]) |
        (static_cast<std::uint32_t>(rndBytes[1]) << 8) |
        (static_cast<std::uint32_t>(rndBytes[2]) << 16) |
        (static_cast<std::uint32_t>(rndBytes[3]) << 24);
    const std::uint64_t maxJitter = base / 5ULL;
    jitter = (maxJitter > 0ULL) ? (static_cast<std::uint64_t>(rnd) % (maxJitter + 1ULL)) : 0ULL;
  }
  secureZero(rndBytes, sizeof(rndBytes));
  const std::uint64_t delay = base + jitter;
  nextProvisionAttemptMs_ = (delay > std::numeric_limits<std::uint64_t>::max() - nowMs)
                                ? std::numeric_limits<std::uint64_t>::max()
                                : (nowMs + delay);
  state_ = ConnectionState::ProvisioningCredentials;
}

void ThingsLinkMQTT::enterProvisioningFailed(Error err, const char* detail) noexcept {
  lastError_ = err;
  state_ = ConnectionState::ProvisioningFailed;
  logDebug(LogLevel::Error, detail != nullptr ? detail : "prov: permanent failure");
  if (errorCb_ != nullptr) {
    errorCb_(err, detail != nullptr ? detail : "provisioning_failed", errorCtx_);
  }
}

bool ThingsLinkMQTT::ensureProvisioningDeviceKey() noexcept {
  if (provDeviceKey_[0] != '\0') {
    return true;
  }
  if (hooks_.deriveDeviceKey == nullptr) {
    return false;
  }
  char derived[65]{};
  if (!hooks_.deriveDeviceKey(derived, sizeof(derived), hooks_.ctx) ||
      !isValidIdentifier(std::string_view(derived))) {
    return false;
  }
  std::memcpy(provDeviceKey_, derived, std::strlen(derived) + 1);
  return true;
}

void ThingsLinkMQTT::driveHttpProvisioningThunk(ThingsLinkMQTT* self,
                                                std::uint64_t nowMs) noexcept {
  if (self != nullptr) {
    self->driveHttpProvisioning(nowMs);
  }
}

bool ThingsLinkMQTT::tryRestoreCredentialsThunk(ThingsLinkMQTT* self) noexcept {
  return (self != nullptr) ? self->tryRestoreCredentialsFromStorage() : false;
}

bool ThingsLinkMQTT::tryRestoreCredentialsFromStorage() noexcept {
  if (storage_ == nullptr) {
    return false;
  }
  scratchCreds_.clear();
  const StorageReadStatus status = ThingsLinkStorage::load(*storage_, scratchCreds_);
  if (status != StorageReadStatus::Found) {
    scratchCreds_.clear();
    return false;
  }

  const std::uint8_t expectedMode =
      (provisioningMode_ == ProvisioningMode::ProjectCertificate)
          ? StoredCredentials::kAuthModeV2
          : StoredCredentials::kAuthModeLegacy;

  bool matched = (scratchCreds_.authMode == expectedMode) &&
                 (std::string_view(scratchCreds_.projectCode) == std::string_view(provProjectCode_));

  if (matched && provisioningMode_ == ProvisioningMode::ProjectCertificate) {
    if (std::string_view(scratchCreds_.projectKey) != std::string_view(provProjectKey_)) {
      matched = false;
    }
    if (matched && provDeviceKeyExplicit_ &&
        std::string_view(scratchCreds_.deviceKey) != std::string_view(provDeviceKey_)) {
      matched = false;
    }
  } else if (matched && provisioningMode_ == ProvisioningMode::ProductSecret) {
    if (provDeviceKey_[0] != '\0' &&
        std::string_view(scratchCreds_.deviceKey) != std::string_view(provDeviceKey_)) {
      matched = false;
    }
  }

  if (!matched) {
    scratchCreds_.clear();
    return false;
  }

  Error applyErr = Error::InvalidCredentials;
  if (expectedMode == StoredCredentials::kAuthModeV2) {
    applyErr = applyV2CredentialsInternal(mqttHost_, scratchCreds_.accessToken,
                                          scratchCreds_.projectKey, scratchCreds_.deviceKey,
                                          mqttPort_);
  } else {
    applyErr = applyLegacyCredentialsInternal(mqttHost_, scratchCreds_.projectCode,
                                              scratchCreds_.deviceKey, scratchCreds_.accessToken,
                                              mqttPort_);
  }
  scratchCreds_.clear();
  if (applyErr != Error::Ok) {
    return false;
  }
  credentialsRestoredFromStorage_ = true;
  if (provisioningMode_ == ProvisioningMode::ProductSecret) {
    secureZero(provProductSecret_, sizeof(provProductSecret_));
  }
  logDebug(LogLevel::Info, "prov: restored persisted credentials from storage");
  return true;
}

void ThingsLinkMQTT::driveHttpProvisioning(std::uint64_t nowMs) noexcept {
  if (nowMs < nextProvisionAttemptMs_) {
    return;
  }
  if (!ensureProvisioningDeviceKey()) {
    enterProvisioningFailed(Error::InvalidIdentity, "prov: device_key derivation failed");
    return;
  }

  if (provisioningMode_ == ProvisioningMode::ProductSecret && storage_ == nullptr) {
    enterProvisioningFailed(Error::StorageFailed, "prov: storage required before product registration");
    return;
  }
  if (httpTransport_ == nullptr) {
    enterProvisioningFailed(Error::Unsupported, "prov: http transport unavailable");
    return;
  }

  certClient_.setTransport(httpTransport_);
  certClient_.setCACert(caCertPem_);
  certClient_.allowInsecureDevelopment(allowInsecureTls_, allowPlaintextTcp_);

  if (provisioningMode_ == ProvisioningMode::ProjectCertificate) {
    logDebug(LogLevel::Info, "prov: fetching project certificate");
    scratchCertResult_.clear();
    const Error err = certClient_.fetchProjectCertificate(
        provApiBaseUrl_, provProjectKey_, provDeviceKey_,
        provTypeKey_, provProductIdentifier_, scratchCertResult_);
    if (err == Error::Ok) {
      const Error applyErr = applyV2CredentialsInternal(
          mqttHost_, scratchCertResult_.accessToken, provProjectKey_,
          scratchCertResult_.protocolDeviceKey, mqttPort_);
      if (applyErr != Error::Ok) {
        scratchCertResult_.clear();
        enterProvisioningFailed(applyErr, "prov: invalid certificate credentials");
        return;
      }
      if (storage_ != nullptr) {
        scratchCreds_.clear();
        scratchCreds_.authMode = StoredCredentials::kAuthModeV2;
        std::memcpy(scratchCreds_.projectCode, projectCode_, std::strlen(projectCode_) + 1);
        std::memcpy(scratchCreds_.deviceKey, deviceKey_, std::strlen(deviceKey_) + 1);
        std::memcpy(scratchCreds_.accessToken, accessToken_, std::strlen(accessToken_) + 1);
        std::memcpy(scratchCreds_.projectKey, projectKey_, std::strlen(projectKey_) + 1);
        if (ThingsLinkStorage::save(*storage_, scratchCreds_) != Error::Ok) {
          logDebug(LogLevel::Warn, "prov: optional certificate cache save failed");
        }
        scratchCreds_.clear();
      }
      scratchCertResult_.clear();
      provFailCount_ = 0;
      nextProvisionAttemptMs_ = 0;
      logDebug(LogLevel::Info, "prov: project certificate obtained");
      return;
    }

    scratchCertResult_.clear();
    if (err == Error::TlsFailed) {
      lastError_ = Error::TlsFailed;
      state_ = ConnectionState::TlsFailed;
      logDebug(LogLevel::Error, "prov: https tls verification failed, halting");
      if (errorCb_ != nullptr) {
        errorCb_(Error::TlsFailed, "provisioning_tls_failed", errorCtx_);
      }
      return;
    }
    if (isRetryableProvisioningError(err)) {
      lastError_ = err;
      logDebug(LogLevel::Warn, "prov: transient certificate error, backing off");
      scheduleProvisionRetry(nowMs);
      return;
    }
    enterProvisioningFailed(err, "prov: certificate request rejected");
    return;
  }

  // ProvisioningMode::ProductSecret
  if (provProductSecret_[0] == '\0') {
    enterProvisioningFailed(Error::InvalidCredentials, "prov: product secret unavailable");
    return;
  }
  logDebug(LogLevel::Info, "prov: registering device with product secret");
  scratchRegResult_.clear();
  const Error err =
      provUseProductId_
          ? certClient_.registerByProductIdentifier(
                provApiBaseUrl_, provProjectCode_, provProductIdentifier_,
                provProductSecret_, provDeviceKey_, scratchRegResult_)
          : certClient_.registerWithProductSecret(
                provApiBaseUrl_, provProjectCode_, provProductKey_,
                provProductSecret_, provDeviceKey_, scratchRegResult_);

  if (err == Error::Ok) {
    scratchCreds_.clear();
    scratchCreds_.authMode = StoredCredentials::kAuthModeLegacy;
    std::memcpy(scratchCreds_.projectCode, provProjectCode_, std::strlen(provProjectCode_) + 1);
    std::memcpy(scratchCreds_.deviceKey, scratchRegResult_.deviceKey,
                std::strlen(scratchRegResult_.deviceKey) + 1);
    std::memcpy(scratchCreds_.accessToken, scratchRegResult_.accessToken,
                std::strlen(scratchRegResult_.accessToken) + 1);

    // Mandatory atomic persist + byte-for-byte read-back verification before connecting MQTT.
    const Error saveErr = ThingsLinkStorage::save(*storage_, scratchCreds_);
    scratchCreds_.clear();
    if (saveErr != Error::Ok) {
      scratchRegResult_.clear();
      enterProvisioningFailed(Error::StorageFailed, "prov: failed to persist one-time token");
      return;
    }

    secureZero(provProductSecret_, sizeof(provProductSecret_));
    const Error applyErr = applyLegacyCredentialsInternal(
        mqttHost_, provProjectCode_, scratchRegResult_.deviceKey,
        scratchRegResult_.accessToken, mqttPort_);
    scratchRegResult_.clear();
    if (applyErr != Error::Ok) {
      enterProvisioningFailed(applyErr, "prov: invalid registration credentials");
      return;
    }
    provFailCount_ = 0;
    nextProvisionAttemptMs_ = 0;
    logDebug(LogLevel::Info, "prov: product registration persisted");
    return;
  }

  scratchRegResult_.clear();
  if (err == Error::TlsFailed) {
    lastError_ = Error::TlsFailed;
    state_ = ConnectionState::TlsFailed;
    logDebug(LogLevel::Error, "prov: https tls verification failed, halting");
    if (errorCb_ != nullptr) {
      errorCb_(Error::TlsFailed, "provisioning_tls_failed", errorCtx_);
    }
    return;
  }
  if (isRetryableProvisioningError(err)) {
    lastError_ = err;
    logDebug(LogLevel::Warn, "prov: transient registration error, backing off");
    scheduleProvisionRetry(nowMs);
    return;
  }
  enterProvisioningFailed(err, "prov: registration request rejected");
}

void ThingsLinkMQTT::scheduleReconnect(std::uint64_t nowMs) noexcept {
  const std::uint64_t base = mqttBaseBackoffMs(mqttFailCount_);
  if (mqttFailCount_ < 5U) {
    ++mqttFailCount_;
  }
  std::uint64_t jitter = 0;
  std::uint8_t rndBytes[4]{};
  if (fillRandomBytes(rndBytes, sizeof(rndBytes))) {
    const std::uint32_t rnd =
        static_cast<std::uint32_t>(rndBytes[0]) |
        (static_cast<std::uint32_t>(rndBytes[1]) << 8) |
        (static_cast<std::uint32_t>(rndBytes[2]) << 16) |
        (static_cast<std::uint32_t>(rndBytes[3]) << 24);
    const std::uint64_t maxJitter = base / 5ULL;  // 0..20%
    jitter = (maxJitter > 0ULL) ? (static_cast<std::uint64_t>(rnd) % (maxJitter + 1ULL)) : 0ULL;
  }
  secureZero(rndBytes, sizeof(rndBytes));
  const std::uint64_t delay = base + jitter;
  nextMqttAttemptMs_ = (delay > std::numeric_limits<std::uint64_t>::max() - nowMs)
                           ? std::numeric_limits<std::uint64_t>::max()
                           : (nowMs + delay);
  state_ = ConnectionState::Reconnecting;
}

void ThingsLinkMQTT::handleSessionDrop(std::uint64_t nowMs, bool notifyDisconnect) noexcept {
  const bool wasConnected = mqttConnected_;
  if (transport_ != nullptr) {
    transport_->disconnect();
  }
  mqttConnected_ = false;
  resetCoreSubscriptions();
  timeSync_.onDisconnect();
  scheduleReconnect(nowMs);
  if (notifyDisconnect && wasConnected && disconnectCb_ != nullptr) {
    disconnectCb_(disconnectCtx_);
  }
}

void ThingsLinkMQTT::startMqttConnect(std::uint64_t nowMs) noexcept {
  if (!credentialsValid_ || transport_ == nullptr) {
    return;
  }
  MqttConnectConfig cfg{};
  cfg.host = mqttHost_;
  cfg.port = mqttPort_;
  cfg.clientId = clientId_;
  if (authMode_ == AuthMode::V2) {
    cfg.username = accessToken_;
    cfg.password = projectKey_;
  } else {
    cfg.username = legacyUser_;
    cfg.password = accessToken_;
  }
  cfg.transportMode = transportMode_;
#if !defined(ARDUINO_ARCH_ESP8266)
  cfg.websocketPath = (transportMode_ == TransportMode::MqttWss)
                          ? ((mqttWsPath_[0] != '\0') ? mqttWsPath_ : kDefaultMqttWssPath)
                          : nullptr;
#else
  cfg.websocketPath = nullptr;
#endif
  // WSS always mandates TLS; allowPlaintextTcp_ must never downgrade WSS to plaintext ws://.
  cfg.useTls = (transportMode_ == TransportMode::MqttWss) ? true : !allowPlaintextTcp_;
  cfg.allowInsecureSkipVerify = allowInsecureTls_;
  cfg.caCertPem = caCertPem_;
  cfg.keepAliveSec = kDefaultKeepAliveSec;
  cfg.networkTimeoutMs = kDefaultNetworkTimeoutMs;
  cfg.cleanSession = true;

  logDebug(LogLevel::Info, "mqtt: connecting");
  const Error err = transport_->connect(cfg);
  if (err == Error::Ok) {
    state_ = ConnectionState::MqttConnecting;
    stateEnteredMs_ = nowMs;
    return;
  }
  lastError_ = err;
  if (err == Error::TlsFailed) {
    state_ = ConnectionState::TlsFailed;
    logDebug(LogLevel::Error, "mqtt: tls config failed, halting auto-reconnect");
    if (errorCb_ != nullptr) {
      errorCb_(Error::TlsFailed, "tls_config_failed", errorCtx_);
    }
    return;
  }
  if (err == Error::AuthRejected) {
    state_ = ConnectionState::AuthRejected;
    logDebug(LogLevel::Error, "mqtt: auth rejected, halting auto-reconnect");
    if (errorCb_ != nullptr) {
      errorCb_(Error::AuthRejected, "auth_rejected", errorCtx_);
    }
    return;
  }
  logDebug(LogLevel::Warn, "mqtt: connect attempt failed, scheduling backoff");
  scheduleReconnect(nowMs);
}

void ThingsLinkMQTT::onTransportEventThunk(const TransportEvent& event, void* ctx) noexcept {
  auto* self = static_cast<ThingsLinkMQTT*>(ctx);
  if (self != nullptr) {
    self->handleTransportEvent(event, self->getMonotonicMs());
  }
}

void ThingsLinkMQTT::handleConnected(std::uint64_t nowMs) noexcept {
  mqttConnected_ = true;
  ++connectionEstablishedCount_;
  resetCoreSubscriptions();
  state_ = ConnectionState::Subscribing;
  stateEnteredMs_ = nowMs;
  logDebug(LogLevel::Info, "mqtt: connected, subscribing core topics");

  if (connectCb_ != nullptr) {
    connectCb_(connectCtx_);
  }
  if (!mqttConnected_ || state_ != ConnectionState::Subscribing) {
    return;  // Caller disconnected or reconfigured inside onConnect.
  }

  const RoutingIdentity id = routing();
  using TopicBuilder = Error (*)(const RoutingIdentity&, char*, std::size_t) noexcept;
  constexpr TopicBuilder kCoreBuilders[kCoreSubCount] = {
      &buildPropertySetTopic,
      &buildPropertyGetReplyTopic,
      &buildCommandDownlinkWildcardTopic,
      &buildTimeReplyTopic,
  };

  for (std::size_t i = 0; i < kCoreSubCount; ++i) {
    if (kCoreBuilders[i](id, scratchTopic_, sizeof(scratchTopic_)) != Error::Ok) {
      lastError_ = Error::InvalidTopic;
      handleSessionDrop(nowMs, true);
      return;
    }
    int pktId = 0;
    const Error subErr = transport_->subscribe(std::string_view(scratchTopic_), 1U, &pktId);
    if (subErr != Error::Ok || pktId <= 0) {
      lastError_ = (subErr != Error::Ok) ? subErr : Error::TransportFailed;
      logDebug(LogLevel::Warn, "mqtt: core subscribe call failed");
      handleSessionDrop(nowMs, true);
      return;
    }
    coreSubPacketIds_[i] = pktId;
  }

  // Re-subscribe all registered DATA downlink streams at QoS 1.
  for (std::size_t i = 0; i < kMaxDataSubscriptions; ++i) {
    if (!dataSubs_[i].active) {
      continue;
    }
    const std::string_view suffix(dataSubs_[i].suffix, dataSubs_[i].suffixLen);
    if (buildDataDownlinkTopic(id, suffix, scratchTopic_, sizeof(scratchTopic_)) == Error::Ok) {
      (void)transport_->subscribe(std::string_view(scratchTopic_), 1U, nullptr);
    }
  }
}

void ThingsLinkMQTT::handleSubscribed(int packetId,
                                      std::uint8_t grantedQos,
                                      std::uint64_t nowMs) noexcept {
  if (!mqttConnected_) {
    return;
  }
  for (std::size_t i = 0; i < kCoreSubCount; ++i) {
    if (coreSubPacketIds_[i] != 0 && coreSubPacketIds_[i] == packetId) {
      if (grantedQos == 0x80U || grantedQos != 1U) {
        lastError_ = Error::TransportFailed;
        logDebug(LogLevel::Error, "mqtt: core suback rejected or downgraded");
        if (errorCb_ != nullptr) {
          errorCb_(Error::TransportFailed, "suback_rejected", errorCtx_);
        }
        handleSessionDrop(nowMs, true);
        return;
      }
      coreSubAcked_[i] = true;
      if (i == 3U) {
        // down/time/reply is now active: start authenticated time sync.
        (void)trySendTimeSyncRequest(nowMs);
      }
      tryPromoteToReady(nowMs);
      return;
    }
  }
}

bool ThingsLinkMQTT::trySendTimeSyncRequest(std::uint64_t nowMs) noexcept {
  if (!mqttConnected_ || transport_ == nullptr || !coreSubAcked_[3]) {
    return false;
  }
  std::uint8_t entropy[16]{};
  if (!fillRandomBytes(entropy, sizeof(entropy))) {
    return false;
  }
  const bool built = timeSync_.beginRequest(routing(), entropy, nowMs, txBuf_);
  secureZero(entropy, sizeof(entropy));
  if (!built) {
    return false;
  }
  const Error pubErr = transport_->publish(
      std::string_view(txBuf_.topic),
      reinterpret_cast<const std::uint8_t*>(txBuf_.payload),
      txBuf_.payloadLen,
      1U,
      false,
      nullptr);
  if (pubErr != Error::Ok) {
    timeSync_.onDisconnect();
    logDebug(LogLevel::Warn, "mqtt: time request publish failed");
    return false;
  }
  logDebug(LogLevel::Debug, "mqtt: time request sent");
  return true;
}

void ThingsLinkMQTT::tryPromoteToReady(std::uint64_t nowMs) noexcept {
  if (!mqttConnected_ || !allCoreSubsAcked()) {
    return;
  }
  if (timeSync_.isSynced(nowMs)) {
    const bool enteringReady = (state_ != ConnectionState::Ready);
    state_ = ConnectionState::Ready;
    mqttFailCount_ = 0;
    nextMqttAttemptMs_ = 0;
    if (enteringReady) {
      logDebug(LogLevel::Info, "mqtt: ready");
      if (readyCb_ != nullptr) {
        readyCb_(readyCtx_);
      }
    }
  } else {
    state_ = ConnectionState::TimeSyncing;
    (void)trySendTimeSyncRequest(nowMs);
  }
}

bool ThingsLinkMQTT::tryDispatchDataMessage(std::string_view topic,
                                            const std::uint8_t* payload,
                                            std::size_t payloadLen) noexcept {
  std::string_view suffix;
  if (!matchDataDownlinkTopic(routing(), topic, suffix)) {
    return false;
  }
  for (std::size_t i = 0; i < kMaxDataSubscriptions; ++i) {
    if (dataSubs_[i].active &&
        std::string_view(dataSubs_[i].suffix, dataSubs_[i].suffixLen) == suffix) {
      logDebugWithId(LogLevel::Debug, "mqtt: data downlink suffix=", suffix);
      if (dataSubs_[i].cb != nullptr) {
        dataSubs_[i].cb(DataMessageEvent{suffix, payload, payloadLen}, dataSubs_[i].ctx);
      }
      return true;
    }
  }
  return true;
}

void ThingsLinkMQTT::handleIncomingMessage(std::string_view topic,
                                           const std::uint8_t* payload,
                                           std::size_t payloadLen,
                                           std::uint64_t nowMs) noexcept {
  if (!credentialsValid_) {
    return;
  }
  if (tryDispatchDataMessage(topic, payload, payloadLen)) {
    return;
  }

  const std::string_view jsonView =
      (payload != nullptr && payloadLen > 0)
          ? std::string_view(reinterpret_cast<const char*>(payload), payloadLen)
          : std::string_view{};

  const Error parseErr = parseDownlink(routing(), topic, jsonView, rxBuf_);
  if (parseErr != Error::Ok) {
    lastError_ = parseErr;
    logDebug(LogLevel::Warn, "mqtt: downlink rejected by strict parser");
    return;
  }

  switch (rxBuf_.kind) {
    case DownlinkKind::TimeReply:
      if (timeSync_.acceptReply(rxBuf_, nowMs)) {
        logDebug(LogLevel::Info, "mqtt: time sync accepted");
        if (timeSyncedCb_ != nullptr) {
          timeSyncedCb_(timeSyncedCtx_);
        }
        tryPromoteToReady(nowMs);
      } else {
        logDebug(LogLevel::Warn, "mqtt: time reply rejected");
      }
      break;

    case DownlinkKind::PropertyGetReply:
      logDebugWithId(LogLevel::Debug, "mqtt: property/get/reply id=", rxBuf_.requestId);
      if (propGetReplyCb_ != nullptr) {
        propGetReplyCb_(
            PropertyGetReplyEvent{
                std::string_view(rxBuf_.requestId),
                std::string_view(rxBuf_.body, rxBuf_.bodyLen)},
            propGetReplyCtx_);
      }
      break;

    case DownlinkKind::Command: {
      const std::string_view cmdId(rxBuf_.requestId);
      DedupSlot* existing = findDedupSlot(true, cmdId);
      if (existing != nullptr) {
        if (existing->hasCachedReply && transport_ != nullptr && mqttConnected_) {
          if (buildCommandReplyTopic(routing(), cmdId, scratchTopic_, sizeof(scratchTopic_)) ==
              Error::Ok) {
            (void)transport_->publish(
                std::string_view(scratchTopic_),
                reinterpret_cast<const std::uint8_t*>(existing->replyPayload),
                existing->replyPayloadLen,
                1U,
                false,
                nullptr);
            logDebugWithId(LogLevel::Info, "mqtt: replayed cached command reply id=", cmdId);
          }
        } else {
          logDebugWithId(LogLevel::Info, "mqtt: duplicate command suppressed id=", cmdId);
        }
        return;
      }
      (void)allocateDedupSlot(true, cmdId);
      logDebugWithId(LogLevel::Debug, "mqtt: command received id=", cmdId);
      if (cmdCb_ != nullptr) {
        cmdCb_(CommandEvent{
                   cmdId,
                   std::string_view(rxBuf_.commandKey),
                   std::string_view(rxBuf_.body, rxBuf_.bodyLen),
                   rxBuf_.attempt},
               cmdCtx_);
      }
      break;
    }

    case DownlinkKind::PropertySet: {
      const std::string_view reqId(rxBuf_.requestId);
      DedupSlot* existing = findDedupSlot(false, reqId);
      if (existing != nullptr) {
        if (existing->hasCachedReply && transport_ != nullptr && mqttConnected_) {
          if (buildPropertySetReplyTopic(routing(), scratchTopic_, sizeof(scratchTopic_)) ==
              Error::Ok) {
            (void)transport_->publish(
                std::string_view(scratchTopic_),
                reinterpret_cast<const std::uint8_t*>(existing->replyPayload),
                existing->replyPayloadLen,
                1U,
                false,
                nullptr);
            logDebugWithId(LogLevel::Info, "mqtt: replayed cached property/set reply id=", reqId);
          }
        } else {
          logDebugWithId(LogLevel::Info, "mqtt: duplicate property/set suppressed id=", reqId);
        }
        return;
      }
      (void)allocateDedupSlot(false, reqId);
      logDebugWithId(LogLevel::Debug, "mqtt: property/set received id=", reqId);
      if (propSetCb_ != nullptr) {
        propSetCb_(PropertySetEvent{
                       reqId,
                       std::string_view(rxBuf_.body, rxBuf_.bodyLen),
                       rxBuf_.attempt},
                   propSetCtx_);
      }
      break;
    }
  }
}

void ThingsLinkMQTT::handleTransportEvent(const TransportEvent& event,
                                          std::uint64_t nowMs) noexcept {
  switch (event.type) {
    case TransportEventType::Connected:
      handleConnected(nowMs);
      break;

    case TransportEventType::Subscribed:
      handleSubscribed(event.packetId, event.grantedQos, nowMs);
      break;

    case TransportEventType::Published:
      logDebug(LogLevel::Debug, "mqtt: puback received");
      break;

    case TransportEventType::Message:
      handleIncomingMessage(event.topic, event.payload, event.payloadLen, nowMs);
      break;

    case TransportEventType::AuthRejected:
      if (provisioningMode_ == ProvisioningMode::ProjectCertificate &&
          credentialsRestoredFromStorage_) {
        if (storage_ != nullptr) {
          (void)ThingsLinkStorage::clear(*storage_);
        }
        if (transport_ != nullptr) {
          transport_->disconnect();
        }
        mqttConnected_ = false;
        credentialsValid_ = false;
        credentialsRestoredFromStorage_ = false;
        authMode_ = AuthMode::None;
        resetCoreSubscriptions();
        timeSync_.onDisconnect();
        secureZero(accessToken_, sizeof(accessToken_));
        secureZero(projectKey_, sizeof(projectKey_));
        secureZero(legacyUser_, sizeof(legacyUser_));
        storageRestoreChecked_ = true;
        provFailCount_ = 0;
        nextProvisionAttemptMs_ = 0;
        stateEnteredMs_ = 0;
        lastError_ = Error::AuthRejected;
        state_ = ConnectionState::ProvisioningCredentials;
        logDebug(LogLevel::Warn,
                 "mqtt: cached certificate auth rejected, refreshing certificate once");
        break;
      }
      lastError_ = Error::AuthRejected;
      mqttConnected_ = false;
      resetCoreSubscriptions();
      timeSync_.onDisconnect();
      if (transport_ != nullptr) {
        transport_->disconnect();
      }
      state_ = ConnectionState::AuthRejected;
      logDebug(LogLevel::Error, "mqtt: authentication rejected, stopping auto-reconnect");
      if (errorCb_ != nullptr) {
        errorCb_(Error::AuthRejected, "auth_rejected", errorCtx_);
      }
      break;

    case TransportEventType::TlsFailed:
      lastError_ = Error::TlsFailed;
      mqttConnected_ = false;
      resetCoreSubscriptions();
      timeSync_.onDisconnect();
      if (transport_ != nullptr) {
        transport_->disconnect();
      }
      state_ = ConnectionState::TlsFailed;
      logDebug(LogLevel::Error, "mqtt: tls verification failed, stopping auto-reconnect");
      if (errorCb_ != nullptr) {
        errorCb_(Error::TlsFailed, "tls_failed", errorCtx_);
      }
      break;

    case TransportEventType::Disconnected:
      if (state_ == ConnectionState::AuthRejected || state_ == ConnectionState::TlsFailed ||
          state_ == ConnectionState::Disconnected || state_ == ConnectionState::Uninitialized ||
          state_ == ConnectionState::ProvisioningCredentials ||
          state_ == ConnectionState::ProvisioningFailed) {
        return;
      }
      logDebug(LogLevel::Warn, "mqtt: disconnected, scheduling reconnect");
      handleSessionDrop(nowMs, true);
      break;
  }
}

void ThingsLinkMQTT::processDelayedTasks(std::uint64_t nowMs) noexcept {
  for (std::size_t i = 0; i < kMaxDelayedTasks; ++i) {
    if (delayedTasks_[i].active && nowMs >= delayedTasks_[i].dueMs) {
      DelayedCallback cb = delayedTasks_[i].cb;
      void* ctx = delayedTasks_[i].ctx;
      delayedTasks_[i] = DelayedTask{};
      if (cb != nullptr) {
        cb(ctx);
      }
    }
  }
}

void ThingsLinkMQTT::loop() noexcept {
  std::uint64_t nowMs = getMonotonicMs();

  const bool dynamicProvActive =
      !credentialsValid_ &&
      (provisioningMode_ == ProvisioningMode::ProjectCertificate ||
       provisioningMode_ == ProvisioningMode::ProductSecret);

  if ((!credentialsValid_ && !dynamicProvActive) ||
      state_ == ConnectionState::Uninitialized ||
      state_ == ConnectionState::Disconnected ||
      state_ == ConnectionState::AuthRejected ||
      state_ == ConnectionState::TlsFailed ||
      state_ == ConnectionState::ProvisioningFailed) {
    processDelayedTasks(nowMs);
    return;
  }

  // 0. Offline credential cache restoration before touching Wi-Fi or HTTP.
  if (dynamicProvActive && !storageRestoreChecked_) {
    if (!ensureProvisioningDeviceKey()) {
      enterProvisioningFailed(Error::InvalidIdentity, "prov: device_key derivation failed");
      processDelayedTasks(nowMs);
      return;
    }
    storageRestoreChecked_ = true;
    if (storageRestoreFn_ != nullptr) {
      (void)storageRestoreFn_(this);
    }
  }

  // 1. Maintain or observe Wi-Fi link.
  const bool wifiUp = isWifiConnected();
  if (!externalWifi_ && wifiSsid_[0] != '\0') {
    const auto action = wifiRetry_.tick(static_cast<std::uint32_t>(nowMs), wifiUp);
    if (action == ThingsLinkWiFiRetry::Action::Connect && hooks_.wifiConnect != nullptr) {
      logDebug(LogLevel::Info, "wifi: initiating station connect");
      hooks_.wifiConnect(wifiSsid_, wifiPass_, hooks_.ctx);
    } else if (action == ThingsLinkWiFiRetry::Action::Disconnect &&
               hooks_.wifiDisconnect != nullptr) {
      logDebug(LogLevel::Warn, "wifi: connect timeout, disconnecting");
      hooks_.wifiDisconnect(hooks_.ctx);
    }
  }

  if (!wifiUp) {
    const bool wasConnected = mqttConnected_;
    if (transport_ != nullptr &&
        (mqttConnected_ || state_ == ConnectionState::MqttConnecting)) {
      transport_->disconnect();
    }
    mqttConnected_ = false;
    resetCoreSubscriptions();
    timeSync_.onDisconnect();
    state_ = ConnectionState::WifiConnecting;
    if (wasConnected && disconnectCb_ != nullptr) {
      disconnectCb_(disconnectCtx_);
    }
    processDelayedTasks(nowMs);
    return;
  }

  if (state_ == ConnectionState::WifiConnecting) {
    if (!credentialsValid_) {
      state_ = ConnectionState::ProvisioningCredentials;
    } else if (mqttFailCount_ > 0U && nowMs < nextMqttAttemptMs_) {
      state_ = ConnectionState::Reconnecting;
    } else {
      state_ = ConnectionState::Idle;
    }
  }

  // 1b. Dynamic HTTPS certificate/registration provisioning when credentials are not yet ready.
  if (!credentialsValid_) {
    if (provisionStepFn_ != nullptr) {
      provisionStepFn_(this, nowMs);
    }
    if (!credentialsValid_) {
      processDelayedTasks(nowMs);
      return;
    }
  }

  // 2. Poll transport events first so connection/subscription/time replies update state.
  if (transport_ != nullptr) {
    transport_->poll(&ThingsLinkMQTT::onTransportEventThunk, this);
  }
  const std::uint64_t postPollMs = getMonotonicMs();
  if (postPollMs > nowMs) {
    nowMs = postPollMs;
  }

  // 2b. Watchdogs for stalled MqttConnecting / Subscribing states.
  if (state_ == ConnectionState::MqttConnecting &&
      nowMs >= stateEnteredMs_ &&
      (nowMs - stateEnteredMs_) >= kMqttConnectTimeoutMs) {
    lastError_ = Error::TransportFailed;
    logDebug(LogLevel::Warn, "mqtt: connect timeout, scheduling backoff");
    handleSessionDrop(nowMs, false);
  } else if (state_ == ConnectionState::Subscribing &&
             nowMs >= stateEnteredMs_ &&
             (nowMs - stateEnteredMs_) >= kSubackTimeoutMs) {
    lastError_ = Error::TransportFailed;
    logDebug(LogLevel::Warn, "mqtt: suback timeout, scheduling backoff");
    handleSessionDrop(nowMs, true);
  }

  // 3. Drive MQTT connect or exponential backoff reconnect.
  if (state_ == ConnectionState::Idle) {
    startMqttConnect(nowMs);
  } else if (state_ == ConnectionState::Reconnecting && nowMs >= nextMqttAttemptMs_) {
    startMqttConnect(nowMs);
  }

  // 4. Drive time synchronization retries and proactive lease renewal.
  if (mqttConnected_ && coreSubAcked_[3]) {
    if (state_ == ConnectionState::Ready && !timeSync_.isSynced(nowMs)) {
      state_ = ConnectionState::TimeSyncing;
      logDebug(LogLevel::Warn, "mqtt: time lease expired, re-syncing");
    } else if (state_ == ConnectionState::TimeSyncing && timeSync_.isSynced(nowMs)) {
      tryPromoteToReady(nowMs);
    }
    if (timeSync_.needsSync(nowMs)) {
      (void)trySendTimeSyncRequest(nowMs);
    }
  }

  // 5. Execute due delayed callbacks.
  processDelayedTasks(nowMs);
}

// --- Business APIs ---

Error ThingsLinkMQTT::reportProperty(std::string_view payloadJson,
                                     std::string_view modelVersion) noexcept {
  if (!credentialsValid_) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  if (!mqttConnected_ || transport_ == nullptr) {
    lastError_ = Error::NotConnected;
    return lastError_;
  }
  if (!allCoreSubsAcked()) {
    lastError_ = Error::NotReady;
    return lastError_;
  }
  TimeEstimate est{};
  if (!timeSync_.estimateUtc(getMonotonicMs(), est)) {
    lastError_ = Error::ClockUntrusted;
    return lastError_;
  }
  std::uint8_t entropy[10]{};
  if (!fillRandomBytes(entropy, sizeof(entropy))) {
    lastError_ = Error::TransportFailed;
    return lastError_;
  }
  char msgId[37]{};
  const Error uuidErr = formatUuidV7(est.midpointMs, true, entropy, msgId);
  secureZero(entropy, sizeof(entropy));
  if (uuidErr != Error::Ok) {
    lastError_ = uuidErr;
    return lastError_;
  }

  const Error encErr = encodePropertyReport(
      routing(), msgId, est.midpointMs, true, payloadJson, modelVersion, txBuf_);
  if (encErr != Error::Ok) {
    lastError_ = encErr;
    return lastError_;
  }
  const Error pubErr = transport_->publish(
      std::string_view(txBuf_.topic),
      reinterpret_cast<const std::uint8_t*>(txBuf_.payload),
      txBuf_.payloadLen,
      1U,
      false,
      nullptr);
  lastError_ = pubErr;
  if (pubErr == Error::Ok) {
    logDebugWithId(LogLevel::Debug, "mqtt: property/report sent id=", msgId);
  }
  return pubErr;
}

Error ThingsLinkMQTT::reportEvent(std::string_view eventKey,
                                  std::string_view paramsJson,
                                  std::string_view modelVersion) noexcept {
  if (!credentialsValid_) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  if (!mqttConnected_ || transport_ == nullptr) {
    lastError_ = Error::NotConnected;
    return lastError_;
  }
  if (!allCoreSubsAcked()) {
    lastError_ = Error::NotReady;
    return lastError_;
  }
  TimeEstimate est{};
  if (!timeSync_.estimateUtc(getMonotonicMs(), est)) {
    lastError_ = Error::ClockUntrusted;
    return lastError_;
  }
  std::uint8_t entropy[10]{};
  if (!fillRandomBytes(entropy, sizeof(entropy))) {
    lastError_ = Error::TransportFailed;
    return lastError_;
  }
  char msgId[37]{};
  const Error uuidErr = formatUuidV7(est.midpointMs, true, entropy, msgId);
  secureZero(entropy, sizeof(entropy));
  if (uuidErr != Error::Ok) {
    lastError_ = uuidErr;
    return lastError_;
  }

  const Error encErr = encodeEventReport(
      routing(), eventKey, msgId, est.midpointMs, true, modelVersion, paramsJson, txBuf_);
  if (encErr != Error::Ok) {
    lastError_ = encErr;
    return lastError_;
  }
  const Error pubErr = transport_->publish(
      std::string_view(txBuf_.topic),
      reinterpret_cast<const std::uint8_t*>(txBuf_.payload),
      txBuf_.payloadLen,
      1U,
      false,
      nullptr);
  lastError_ = pubErr;
  if (pubErr == Error::Ok) {
    logDebugWithId(LogLevel::Debug, "mqtt: event sent id=", msgId);
  }
  return pubErr;
}

Error ThingsLinkMQTT::getProperties(const std::string_view* keys,
                                    std::size_t keyCount,
                                    char (*outRequestId33)[33]) noexcept {
  if (outRequestId33 != nullptr) {
    std::memset(*outRequestId33, 0, sizeof(*outRequestId33));
  }
  if (!credentialsValid_) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  if (!mqttConnected_ || transport_ == nullptr) {
    lastError_ = Error::NotConnected;
    return lastError_;
  }
  if (!allCoreSubsAcked()) {
    lastError_ = Error::NotReady;
    return lastError_;
  }
  std::uint8_t entropy[16]{};
  if (!fillRandomBytes(entropy, sizeof(entropy))) {
    lastError_ = Error::TransportFailed;
    return lastError_;
  }
  char reqId[33]{};
  formatHex32(entropy, reqId);
  secureZero(entropy, sizeof(entropy));

  const Error encErr = encodePropertyGet(routing(), std::string_view(reqId, 32), keys, keyCount, txBuf_);
  if (encErr != Error::Ok) {
    lastError_ = encErr;
    return lastError_;
  }
  const Error pubErr = transport_->publish(
      std::string_view(txBuf_.topic),
      reinterpret_cast<const std::uint8_t*>(txBuf_.payload),
      txBuf_.payloadLen,
      1U,
      false,
      nullptr);
  lastError_ = pubErr;
  if (pubErr == Error::Ok) {
    if (outRequestId33 != nullptr) {
      std::memcpy(*outRequestId33, reqId, sizeof(reqId));
    }
    logDebugWithId(LogLevel::Debug, "mqtt: property/get sent id=", reqId);
  }
  return pubErr;
}

Error ThingsLinkMQTT::sendReplyCommon(bool isPropertySet,
                                      std::string_view correlationId,
                                      ReplyStatus status,
                                      std::string_view outputJson,
                                      std::string_view errorCode,
                                      std::string_view errorMessage) noexcept {
  if (!credentialsValid_) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  if (!mqttConnected_ || transport_ == nullptr) {
    lastError_ = Error::NotConnected;
    return lastError_;
  }
  TimeEstimate est{};
  if (!timeSync_.estimateUtc(getMonotonicMs(), est)) {
    lastError_ = Error::ClockUntrusted;
    return lastError_;
  }
  std::uint8_t entropy[10]{};
  if (!fillRandomBytes(entropy, sizeof(entropy))) {
    lastError_ = Error::TransportFailed;
    return lastError_;
  }
  char msgId[37]{};
  const Error uuidErr = formatUuidV7(est.midpointMs, true, entropy, msgId);
  secureZero(entropy, sizeof(entropy));
  if (uuidErr != Error::Ok) {
    lastError_ = uuidErr;
    return lastError_;
  }

  const Error encErr =
      isPropertySet
          ? encodePropertySetReply(routing(), correlationId, msgId, est.midpointMs, true,
                                   status, outputJson, errorCode, errorMessage, txBuf_)
          : encodeCommandReply(routing(), correlationId, msgId, est.midpointMs, true,
                               status, outputJson, errorCode, errorMessage, txBuf_);
  if (encErr != Error::Ok) {
    lastError_ = encErr;
    return lastError_;
  }

  const Error pubErr = transport_->publish(
      std::string_view(txBuf_.topic),
      reinterpret_cast<const std::uint8_t*>(txBuf_.payload),
      txBuf_.payloadLen,
      1U,
      false,
      nullptr);
  lastError_ = pubErr;
  if (pubErr != Error::Ok) {
    return pubErr;
  }

  // Cache terminal reply bytes (Success/Failed) for idempotent QoS 1 redelivery replay.
  if (status == ReplyStatus::Success || status == ReplyStatus::Failed) {
    DedupSlot* slot = findDedupSlot(!isPropertySet, correlationId);
    if (slot != nullptr) {
      if (txBuf_.payloadLen <= kDedupReplyMaxBytes) {
        std::memcpy(slot->replyPayload, txBuf_.payload, txBuf_.payloadLen);
        slot->replyPayload[txBuf_.payloadLen] = '\0';
        slot->replyPayloadLen = txBuf_.payloadLen;
        slot->hasCachedReply = true;
        slot->terminalUnbuffered = false;
      } else {
        slot->replyPayload[0] = '\0';
        slot->replyPayloadLen = 0;
        slot->hasCachedReply = false;
        slot->terminalUnbuffered = true;
      }
    }
  }

  logDebugWithId(LogLevel::Debug,
                 isPropertySet ? "mqtt: property/set/reply sent id=" : "mqtt: command/reply sent id=",
                 correlationId);
  return Error::Ok;
}

Error ThingsLinkMQTT::replyPropertySet(std::string_view requestId,
                                       ReplyStatus status,
                                       std::string_view outputJson,
                                       std::string_view errorCode,
                                       std::string_view errorMessage) noexcept {
  return sendReplyCommon(true, requestId, status, outputJson, errorCode, errorMessage);
}

Error ThingsLinkMQTT::replyCommand(std::string_view commandId,
                                   ReplyStatus status,
                                   std::string_view outputJson,
                                   std::string_view errorCode,
                                   std::string_view errorMessage) noexcept {
  return sendReplyCommon(false, commandId, status, outputJson, errorCode, errorMessage);
}

Error ThingsLinkMQTT::publishData(std::string_view streamSuffix,
                                  const std::uint8_t* payload,
                                  std::size_t len,
                                  std::uint8_t qos) noexcept {
  if (!credentialsValid_) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  if (qos > 1U || (len > 0 && payload == nullptr)) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  if (len > kMaxJsonBytes) {
    lastError_ = Error::TooLarge;
    return lastError_;
  }
  if (!mqttConnected_ || transport_ == nullptr) {
    lastError_ = Error::NotConnected;
    return lastError_;
  }
  const Error topicErr =
      buildDataUplinkTopic(routing(), streamSuffix, scratchTopic_, sizeof(scratchTopic_));
  if (topicErr != Error::Ok) {
    lastError_ = topicErr;
    return lastError_;
  }
  const Error pubErr =
      transport_->publish(std::string_view(scratchTopic_), payload, len, qos, false, nullptr);
  lastError_ = pubErr;
  if (pubErr == Error::Ok) {
    logDebugWithId(LogLevel::Debug, "mqtt: data uplink suffix=", streamSuffix);
  }
  return pubErr;
}

Error ThingsLinkMQTT::publishData(std::string_view streamSuffix,
                                  std::string_view text,
                                  std::uint8_t qos) noexcept {
  return publishData(streamSuffix,
                     reinterpret_cast<const std::uint8_t*>(text.data()),
                     text.size(),
                     qos);
}

Error ThingsLinkMQTT::subscribeData(std::string_view streamSuffix,
                                    DataCallback cb,
                                    void* ctx) noexcept {
  if (!isValidDataStreamSuffix(streamSuffix)) {
    lastError_ = Error::InvalidTopic;
    return lastError_;
  }
  if (streamSuffix.size() >= DataSubscription::kSuffixCap) {
    lastError_ = Error::TooLarge;
    return lastError_;
  }
  if (cb == nullptr) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }

  DataSubscription* target = nullptr;
  for (std::size_t i = 0; i < kMaxDataSubscriptions; ++i) {
    if (dataSubs_[i].active &&
        std::string_view(dataSubs_[i].suffix, dataSubs_[i].suffixLen) == streamSuffix) {
      target = &dataSubs_[i];
      break;
    }
  }
  if (target == nullptr) {
    for (std::size_t i = 0; i < kMaxDataSubscriptions; ++i) {
      if (!dataSubs_[i].active) {
        target = &dataSubs_[i];
        break;
      }
    }
  }
  if (target == nullptr) {
    lastError_ = Error::QueueFull;
    return lastError_;
  }

  if (mqttConnected_ && credentialsValid_ && transport_ != nullptr) {
    const Error topicErr =
        buildDataDownlinkTopic(routing(), streamSuffix, scratchTopic_, sizeof(scratchTopic_));
    if (topicErr != Error::Ok) {
      lastError_ = topicErr;
      return lastError_;
    }
    const Error subErr = transport_->subscribe(std::string_view(scratchTopic_), 1U, nullptr);
    if (subErr != Error::Ok) {
      lastError_ = subErr;
      return lastError_;
    }
  }

  target->active = true;
  target->suffixLen = streamSuffix.size();
  std::memcpy(target->suffix, streamSuffix.data(), target->suffixLen);
  target->suffix[target->suffixLen] = '\0';
  target->cb = cb;
  target->ctx = ctx;
  lastError_ = Error::Ok;
  return Error::Ok;
}

Error ThingsLinkMQTT::unsubscribeData(std::string_view streamSuffix) noexcept {
  if (!isValidDataStreamSuffix(streamSuffix)) {
    lastError_ = Error::InvalidTopic;
    return lastError_;
  }
  for (std::size_t i = 0; i < kMaxDataSubscriptions; ++i) {
    if (dataSubs_[i].active &&
        std::string_view(dataSubs_[i].suffix, dataSubs_[i].suffixLen) == streamSuffix) {
      dataSubs_[i] = DataSubscription{};
      if (mqttConnected_ && credentialsValid_ && transport_ != nullptr) {
        if (buildDataDownlinkTopic(routing(), streamSuffix, scratchTopic_, sizeof(scratchTopic_)) ==
            Error::Ok) {
          (void)transport_->unsubscribe(std::string_view(scratchTopic_), nullptr);
        }
      }
      lastError_ = Error::Ok;
      return Error::Ok;
    }
  }
  lastError_ = Error::InvalidArgument;
  return lastError_;
}

Error ThingsLinkMQTT::reportRuntimeLog(LogLevel level,
                                       std::string_view component,
                                       std::string_view message) noexcept {
  if (!credentialsValid_) {
    lastError_ = Error::InvalidCredentials;
    return lastError_;
  }
  if (!mqttConnected_ || transport_ == nullptr) {
    lastError_ = Error::NotConnected;
    return lastError_;
  }

  std::uint8_t entropy[16]{};
  if (!bootIdInitialized_) {
    if (!fillRandomBytes(entropy, sizeof(entropy))) {
      lastError_ = Error::TransportFailed;
      return lastError_;
    }
    formatUuidV4(entropy, bootId_);
    secureZero(entropy, sizeof(entropy));
    bootIdInitialized_ = true;
  }

  if (!fillRandomBytes(entropy, sizeof(entropy))) {
    lastError_ = Error::TransportFailed;
    return lastError_;
  }
  char msgId[37]{};
  formatUuidV4(entropy, msgId);
  secureZero(entropy, sizeof(entropy));

  const std::uint64_t uptimeMs = getMonotonicMs();
  const Error encErr = encodeRuntimeLog(
      routing(), msgId, bootId_, logSequence_, uptimeMs, level, component, message, txBuf_);
  if (encErr != Error::Ok) {
    lastError_ = encErr;
    return lastError_;
  }

  const Error pubErr = transport_->publish(
      std::string_view(txBuf_.topic),
      reinterpret_cast<const std::uint8_t*>(txBuf_.payload),
      txBuf_.payloadLen,
      1U,
      false,
      nullptr);
  lastError_ = pubErr;
  if (pubErr == Error::Ok) {
    if (logSequence_ < kMaxSignedInt64) {
      ++logSequence_;
    }
    logDebugWithId(LogLevel::Debug, "mqtt: runtime log sent id=", msgId);
  }
  return pubErr;
}

Error ThingsLinkMQTT::reportDeviceInfo(std::string_view fwVersion,
                                       std::string_view sdkVersion) noexcept {
  if (sdkVersion.empty() || sdkVersion.size() > 32 || fwVersion.size() > 64 ||
      !isValidUtf8(sdkVersion) || !isValidUtf8(fwVersion) ||
      hasAsciiControlChar(sdkVersion) || hasAsciiControlChar(fwVersion)) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }

  // Build escaped JSON directly in a compact single buffer to keep stack frame small.
  char jsonBuf[256]{};
  std::size_t pos = 0;
  auto appendRaw = [&](std::string_view sv) noexcept -> bool {
    if (sv.size() >= sizeof(jsonBuf) - pos) {
      return false;
    }
    std::memcpy(jsonBuf + pos, sv.data(), sv.size());
    pos += sv.size();
    jsonBuf[pos] = '\0';
    return true;
  };
  auto appendEscaped = [&](std::string_view sv) noexcept -> bool {
    std::size_t written = 0;
    if (escapeJsonString(sv, jsonBuf + pos, sizeof(jsonBuf) - pos, &written) != Error::Ok) {
      return false;
    }
    pos += written;
    return true;
  };

  if (!appendRaw("{\"sdkVersion\":") || !appendEscaped(sdkVersion)) {
    lastError_ = Error::BufferTooSmall;
    return lastError_;
  }
  if (!fwVersion.empty()) {
    if (!appendRaw(",\"fwVersion\":") || !appendEscaped(fwVersion)) {
      lastError_ = Error::BufferTooSmall;
      return lastError_;
    }
  }
  if (!appendRaw("}")) {
    lastError_ = Error::BufferTooSmall;
    return lastError_;
  }
  return reportProperty(std::string_view(jsonBuf, pos), "");
}

Error ThingsLinkMQTT::executeDelayed(std::uint64_t delayMs,
                                     DelayedCallback cb,
                                     void* ctx) noexcept {
  if (cb == nullptr) {
    lastError_ = Error::InvalidArgument;
    return lastError_;
  }
  for (std::size_t i = 0; i < kMaxDelayedTasks; ++i) {
    if (!delayedTasks_[i].active) {
      const std::uint64_t nowMs = getMonotonicMs();
      delayedTasks_[i].active = true;
      delayedTasks_[i].dueMs =
          (delayMs > std::numeric_limits<std::uint64_t>::max() - nowMs)
              ? std::numeric_limits<std::uint64_t>::max()
              : (nowMs + delayMs);
      delayedTasks_[i].cb = cb;
      delayedTasks_[i].ctx = ctx;
      return Error::Ok;
    }
  }
  lastError_ = Error::QueueFull;
  return lastError_;
}

}  // namespace thingslink::esp
