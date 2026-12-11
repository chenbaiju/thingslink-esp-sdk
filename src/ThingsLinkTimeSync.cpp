#include "ThingsLinkTimeSync.h"

#include <cstring>
#include <limits>

namespace thingslink::esp {

ThingsLinkTimeSync::ThingsLinkTimeSync(std::uint64_t maxRttMs,
                                       std::uint64_t leaseTtlMs,
                                       std::uint64_t retryCooldownMs) noexcept
    : maxRttMs_(maxRttMs),
      leaseTtlMs_(leaseTtlMs),
      retryCooldownMs_(retryCooldownMs) {}

ThingsLinkTimeSync::~ThingsLinkTimeSync() noexcept {
  secureZero(nonce_, sizeof(nonce_));
}

bool ThingsLinkTimeSync::beginRequest(const RoutingIdentity& routing,
                                      const std::uint8_t (&entropy16)[16],
                                      std::uint64_t nowMs,
                                      OutboundMessage& outOutbound) noexcept {
  outOutbound.clear();

  if (pending_ && nowMs >= sentMs_ && (nowMs - sentMs_) <= maxRttMs_) {
    return false;
  }
  if (hasLastAttempt_ && nowMs >= lastAttemptMs_ && (nowMs - lastAttemptMs_) < retryCooldownMs_) {
    return false;
  }

  char candidateNonce[33]{};
  formatHex32(entropy16, candidateNonce);

  if (encodeTimeRequest(routing, std::string_view(candidateNonce, 32), outOutbound) != Error::Ok) {
    secureZero(candidateNonce, sizeof(candidateNonce));
    outOutbound.clear();
    return false;
  }

  std::memcpy(nonce_, candidateNonce, sizeof(nonce_));
  secureZero(candidateNonce, sizeof(candidateNonce));
  sentMs_ = nowMs;
  lastAttemptMs_ = nowMs;
  hasLastAttempt_ = true;
  pending_ = true;
  return true;
}

bool ThingsLinkTimeSync::acceptReply(const DownlinkMessage& downlink, std::uint64_t nowMs) noexcept {
  if (!pending_ || downlink.kind != DownlinkKind::TimeReply) {
    return false;
  }
  if (downlink.requestId[32] != '\0') {
    return false;
  }
  for (std::size_t i = 0; i < 32; ++i) {
    if (downlink.requestId[i] != nonce_[i]) {
      return false;
    }
  }

  // Consume the matched nonce regardless of RTT or clock sanity so it cannot be replayed.
  pending_ = false;
  secureZero(nonce_, sizeof(nonce_));

  if (nowMs < sentMs_) {
    return false;
  }
  const std::uint64_t rtt = nowMs - sentMs_;
  if (rtt > maxRttMs_ || !isPlausibleUtcMs(downlink.serverTimeMs)) {
    return false;
  }

  const std::uint64_t halfRtt = rtt / 2ULL;
  const std::uint64_t ceilHalf = halfRtt + (rtt & 1ULL);
  constexpr std::uint64_t kMaxPlausibleRttSpan = kMaxPlausibleUtcMs - kMinPlausibleUtcMs;
  if (rtt > kMaxPlausibleRttSpan ||
      halfRtt > std::numeric_limits<std::uint64_t>::max() - downlink.serverTimeMs ||
      ceilHalf > std::numeric_limits<std::uint64_t>::max() - 1ULL) {
    return false;
  }

  midpointMs_ = downlink.serverTimeMs + halfRtt;
  uncertaintyMs_ = ceilHalf + 1ULL;
  receivedMs_ = nowMs;
  valid_ = true;
  return true;
}

bool ThingsLinkTimeSync::estimateUtc(std::uint64_t nowMs, TimeEstimate& outEstimate) const noexcept {
  outEstimate = TimeEstimate{};
  if (!isSynced(nowMs)) {
    return false;
  }
  const std::uint64_t elapsed = nowMs - receivedMs_;
  if (elapsed > std::numeric_limits<std::uint64_t>::max() - midpointMs_) {
    return false;
  }
  outEstimate.midpointMs = midpointMs_ + elapsed;
  outEstimate.uncertaintyMs = uncertaintyMs_;
  return true;
}

bool ThingsLinkTimeSync::isSynced(std::uint64_t nowMs) const noexcept {
  return valid_ && nowMs >= receivedMs_ && (nowMs - receivedMs_) <= leaseTtlMs_;
}

bool ThingsLinkTimeSync::needsSync(std::uint64_t nowMs) const noexcept {
  if (!isSynced(nowMs)) {
    return true;
  }
  const std::uint64_t elapsed = nowMs - receivedMs_;
  const std::uint64_t remaining = leaseTtlMs_ - elapsed;
  const std::uint64_t fifthFloor = leaseTtlMs_ / 5ULL;
  const bool hasRemainder = (leaseTtlMs_ % 5ULL) != 0ULL;
  return remaining < fifthFloor || (remaining == fifthFloor && hasRemainder);
}

void ThingsLinkTimeSync::onDisconnect() noexcept {
  pending_ = false;
  secureZero(nonce_, sizeof(nonce_));
}

void ThingsLinkTimeSync::reset() noexcept {
  pending_ = false;
  valid_ = false;
  hasLastAttempt_ = false;
  sentMs_ = 0;
  lastAttemptMs_ = 0;
  receivedMs_ = 0;
  midpointMs_ = 0;
  uncertaintyMs_ = 0;
  secureZero(nonce_, sizeof(nonce_));
}

}  // namespace thingslink::esp
