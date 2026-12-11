#ifndef THINGSLINK_ESP_SDK_PROTOCOL_H
#define THINGSLINK_ESP_SDK_PROTOCOL_H

#include "ThingsLinkConfig.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace thingslink::esp {

// --- Identifier, credential, time, and UTF-8 validators / formatters ---

bool isValidIdentifier(std::string_view sv) noexcept;
bool isValidRoutingIdentity(const RoutingIdentity& routing) noexcept;
bool isValidPropertyKey(std::string_view sv) noexcept;
bool isValidProductIdentifier(std::string_view sv) noexcept;
bool isValidDataStreamSuffix(std::string_view sv) noexcept;
bool isValidAccessToken(std::string_view sv) noexcept;
bool isValidUtf8(std::string_view sv) noexcept;

Error parseProjectKey(std::string_view projectKey,
                      char* outProjectCode,
                      std::size_t outCap) noexcept;

bool isValidModelVersion(std::string_view sv,
                         std::uint64_t maxPart = kMaxPropertyModelVersionPart) noexcept;

bool isValidUuidV7(std::string_view sv) noexcept;
bool isValidUuidV4(std::string_view sv) noexcept;
bool isValidHex32(std::string_view sv) noexcept;

Error formatUuidV7(std::uint64_t utcMs,
                   bool clockTrusted,
                   const std::uint8_t (&entropy10)[10],
                   char (&out37)[37]) noexcept;

inline Error formatUuidV7(std::uint64_t utcMs,
                          bool clockTrusted,
                          const std::array<std::uint8_t, 10>& entropy10,
                          char (&out37)[37]) noexcept {
  std::uint8_t raw[10]{};
  for (std::size_t i = 0; i < 10; ++i) {
    raw[i] = entropy10[i];
  }
  const Error err = formatUuidV7(utcMs, clockTrusted, raw, out37);
  secureZero(raw, sizeof(raw));
  return err;
}

void formatUuidV4(const std::uint8_t (&entropy16)[16], char (&out37)[37]) noexcept;

inline void formatUuidV4(const std::array<std::uint8_t, 16>& entropy16,
                         char (&out37)[37]) noexcept {
  std::uint8_t raw[16]{};
  for (std::size_t i = 0; i < 16; ++i) {
    raw[i] = entropy16[i];
  }
  formatUuidV4(raw, out37);
  secureZero(raw, sizeof(raw));
}

void formatHex32(const std::uint8_t (&entropy16)[16], char (&out33)[33]) noexcept;

inline void formatHex32(const std::array<std::uint8_t, 16>& entropy16,
                        char (&out33)[33]) noexcept {
  std::uint8_t raw[16]{};
  for (std::size_t i = 0; i < 16; ++i) {
    raw[i] = entropy16[i];
  }
  formatHex32(raw, out33);
  secureZero(raw, sizeof(raw));
}

bool isPlausibleUtcMs(std::uint64_t utcMs) noexcept;

Error formatRfc3339Utc(std::uint64_t utcMs,
                       bool clockTrusted,
                       char (&out32)[32]) noexcept;

Error deriveDeviceKeyFromMac(const std::uint8_t (&mac6)[6],
                             std::string_view prefix,
                             char* out,
                             std::size_t outCap) noexcept;

inline Error deriveDeviceKeyFromMac(const std::array<std::uint8_t, 6>& mac6,
                                    std::string_view prefix,
                                    char* out,
                                    std::size_t outCap) noexcept {
  const std::uint8_t raw[6] = {mac6[0], mac6[1], mac6[2], mac6[3], mac6[4], mac6[5]};
  return deriveDeviceKeyFromMac(raw, prefix, out, outCap);
}

// --- Safe Client ID and MQTT Topic builders (public RoutingIdentity only) ---

Error buildClientId(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;
Error buildPropertyReportTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;
Error buildPropertySetTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;
Error buildPropertySetReplyTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;
Error buildPropertyGetTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;
Error buildPropertyGetReplyTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;
Error buildEventReportTopic(const RoutingIdentity& routing,
                            std::string_view eventKey,
                            char* out,
                            std::size_t outCap) noexcept;
Error buildCommandDownlinkWildcardTopic(const RoutingIdentity& routing,
                                        char* out,
                                        std::size_t outCap) noexcept;
Error buildCommandReplyTopic(const RoutingIdentity& routing,
                             std::string_view commandId,
                             char* out,
                             std::size_t outCap) noexcept;
Error buildDataUplinkTopic(const RoutingIdentity& routing,
                           std::string_view streamSuffix,
                           char* out,
                           std::size_t outCap) noexcept;
Error buildDataDownlinkTopic(const RoutingIdentity& routing,
                             std::string_view streamSuffix,
                             char* out,
                             std::size_t outCap) noexcept;
Error buildRuntimeLogTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;
Error buildTimeRequestTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;
Error buildTimeReplyTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept;

// --- Strict RFC 8259 JSON validation and safe string escaping ---

Error validateJson(std::string_view json) noexcept;
Error escapeJsonString(std::string_view input,
                       char* out,
                       std::size_t outCap,
                       std::size_t* outLen = nullptr) noexcept;

// --- Uplink envelope encoders (clear OutboundMessage on any error) ---

Error encodePropertyReport(const RoutingIdentity& routing,
                           std::string_view messageId,
                           std::uint64_t utcMs,
                           bool clockTrusted,
                           std::string_view payloadJson,
                           std::string_view modelVersion,
                           OutboundMessage& out) noexcept;

Error encodeEventReport(const RoutingIdentity& routing,
                        std::string_view eventKey,
                        std::string_view messageId,
                        std::uint64_t utcMs,
                        bool clockTrusted,
                        std::string_view modelVersion,
                        std::string_view paramsJson,
                        OutboundMessage& out) noexcept;

Error encodePropertyGet(const RoutingIdentity& routing,
                        std::string_view requestIdHex32,
                        const std::string_view* keys,
                        std::size_t keyCount,
                        OutboundMessage& out) noexcept;

Error encodeCommandReply(const RoutingIdentity& routing,
                         std::string_view commandId,
                         std::string_view messageId,
                         std::uint64_t utcMs,
                         bool clockTrusted,
                         ReplyStatus status,
                         std::string_view outputJson,
                         std::string_view errorCode,
                         std::string_view errorMessage,
                         OutboundMessage& out) noexcept;

Error encodePropertySetReply(const RoutingIdentity& routing,
                             std::string_view requestId,
                             std::string_view messageId,
                             std::uint64_t utcMs,
                             bool clockTrusted,
                             ReplyStatus status,
                             std::string_view outputJson,
                             std::string_view errorCode,
                             std::string_view errorMessage,
                             OutboundMessage& out) noexcept;

Error encodeTimeRequest(const RoutingIdentity& routing,
                        std::string_view nonceHex32,
                        OutboundMessage& out) noexcept;

Error encodeRuntimeLog(const RoutingIdentity& routing,
                       std::string_view messageId,
                       std::string_view bootIdUuid4,
                       std::uint64_t sequence,
                       std::uint64_t uptimeMs,
                       LogLevel level,
                       std::string_view component,
                       std::string_view message,
                       OutboundMessage& out) noexcept;

// --- Downlink message parser (clear DownlinkMessage on any error) ---

Error parseDownlink(const RoutingIdentity& routing,
                    std::string_view topic,
                    std::string_view json,
                    DownlinkMessage& out) noexcept;

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_PROTOCOL_H
