#ifndef THINGSLINK_ESP_SDK_TIME_SYNC_H
#define THINGSLINK_ESP_SDK_TIME_SYNC_H

#include "ThingsLinkConfig.h"
#include "ThingsLinkProtocol.h"

#include <array>
#include <cstdint>

namespace thingslink::esp {

class ThingsLinkTimeSync {
 public:
  static constexpr std::uint64_t kDefaultMaxRttMs = 2000ULL;
  static constexpr std::uint64_t kDefaultLeaseTtlMs = 600000ULL;
  static constexpr std::uint64_t kDefaultRetryCooldownMs = 2000ULL;

  explicit ThingsLinkTimeSync(std::uint64_t maxRttMs = kDefaultMaxRttMs,
                              std::uint64_t leaseTtlMs = kDefaultLeaseTtlMs,
                              std::uint64_t retryCooldownMs = kDefaultRetryCooldownMs) noexcept;

  ~ThingsLinkTimeSync() noexcept;

  bool beginRequest(const RoutingIdentity& routing,
                    const std::uint8_t (&entropy16)[16],
                    std::uint64_t nowMs,
                    OutboundMessage& outOutbound) noexcept;

  bool beginRequest(const RoutingIdentity& routing,
                    const std::array<std::uint8_t, 16>& entropy16,
                    std::uint64_t nowMs,
                    OutboundMessage& outOutbound) noexcept {
    std::uint8_t raw[16]{};
    for (std::size_t i = 0; i < 16; ++i) {
      raw[i] = entropy16[i];
    }
    const bool ok = beginRequest(routing, raw, nowMs, outOutbound);
    secureZero(raw, sizeof(raw));
    return ok;
  }

  bool acceptReply(const DownlinkMessage& downlink, std::uint64_t nowMs) noexcept;

  bool estimateUtc(std::uint64_t nowMs, TimeEstimate& outEstimate) const noexcept;

  bool isSynced(std::uint64_t nowMs) const noexcept;

  bool needsSync(std::uint64_t nowMs) const noexcept;

  void onDisconnect() noexcept;

  void reset() noexcept;

  bool isPending() const noexcept { return pending_; }
  std::uint64_t maxRttMs() const noexcept { return maxRttMs_; }
  std::uint64_t leaseTtlMs() const noexcept { return leaseTtlMs_; }
  std::uint64_t retryCooldownMs() const noexcept { return retryCooldownMs_; }

 private:
  std::uint64_t maxRttMs_{kDefaultMaxRttMs};
  std::uint64_t leaseTtlMs_{kDefaultLeaseTtlMs};
  std::uint64_t retryCooldownMs_{kDefaultRetryCooldownMs};

  char nonce_[33]{};
  bool pending_{false};
  bool valid_{false};
  bool hasLastAttempt_{false};
  std::uint64_t sentMs_{0};
  std::uint64_t lastAttemptMs_{0};
  std::uint64_t receivedMs_{0};
  std::uint64_t midpointMs_{0};
  std::uint64_t uncertaintyMs_{0};
};

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_TIME_SYNC_H
