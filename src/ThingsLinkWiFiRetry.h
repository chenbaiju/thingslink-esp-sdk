#ifndef THINGSLINK_ESP_SDK_WIFI_RETRY_H
#define THINGSLINK_ESP_SDK_WIFI_RETRY_H

#include <cstdint>

namespace thingslink::esp {

class ThingsLinkWiFiRetry {
 public:
  enum class State : std::uint8_t {
    Idle = 0,
    Connecting,
    Waiting,
    Online
  };

  enum class Action : std::uint8_t {
    None = 0,
    Connect,
    Disconnect
  };

  static constexpr std::uint32_t kDefaultConnectTimeoutMs = 15000U;
  static constexpr std::uint32_t kMaxJitterMs = 1000U;
  static constexpr std::uint32_t kDefaultRngSeed = 0x9E3779B9U;

  explicit ThingsLinkWiFiRetry(std::uint32_t connectTimeoutMs = kDefaultConnectTimeoutMs,
                               std::uint32_t rngSeed = kDefaultRngSeed) noexcept
      : connectTimeoutMs_(connectTimeoutMs),
        rngState_(rngSeed == 0U ? kDefaultRngSeed : rngSeed) {}

  Action tick(std::uint32_t nowMs, bool wifiConnected) noexcept {
    if (wifiConnected) {
      state_ = State::Online;
      attempt_ = 0;
      currentWaitMs_ = 0;
      stateEnteredMs_ = nowMs;
      return Action::None;
    }

    switch (state_) {
      case State::Idle:
        state_ = State::Connecting;
        stateEnteredMs_ = nowMs;
        return Action::Connect;

      case State::Connecting: {
        const std::uint32_t elapsed = static_cast<std::uint32_t>(nowMs - stateEnteredMs_);
        if (elapsed >= connectTimeoutMs_) {
          enterWaiting(nowMs);
          return Action::Disconnect;
        }
        return Action::None;
      }

      case State::Waiting: {
        const std::uint32_t elapsed = static_cast<std::uint32_t>(nowMs - stateEnteredMs_);
        if (elapsed >= currentWaitMs_) {
          state_ = State::Connecting;
          stateEnteredMs_ = nowMs;
          return Action::Connect;
        }
        return Action::None;
      }

      case State::Online:
        enterWaiting(nowMs);
        return Action::None;
    }

    return Action::None;
  }

  void onConnectFailed(std::uint32_t nowMs) noexcept {
    if (state_ == State::Connecting) {
      enterWaiting(nowMs);
    }
  }

  void reset() noexcept {
    state_ = State::Idle;
    attempt_ = 0;
    stateEnteredMs_ = 0;
    currentWaitMs_ = 0;
  }

  void setSeed(std::uint32_t rngSeed) noexcept {
    rngState_ = (rngSeed == 0U) ? kDefaultRngSeed : rngSeed;
  }

  State state() const noexcept { return state_; }
  std::uint32_t attemptCount() const noexcept { return attempt_; }
  std::uint32_t currentWaitMs() const noexcept { return currentWaitMs_; }
  std::uint32_t connectTimeoutMs() const noexcept { return connectTimeoutMs_; }

  static constexpr std::uint32_t baseBackoffMs(std::uint32_t attempt) noexcept {
    switch (attempt) {
      case 0U:
        return 5000U;
      case 1U:
        return 10000U;
      case 2U:
        return 20000U;
      default:
        return 30000U;
    }
  }

 private:
  std::uint32_t nextRandom() noexcept {
    std::uint32_t x = rngState_;
    if (x == 0U) {
      x = kDefaultRngSeed;
    }
    x ^= (x << 13);
    x ^= (x >> 17);
    x ^= (x << 5);
    rngState_ = x;
    return x;
  }

  std::uint32_t nextJitterMs() noexcept {
    return nextRandom() % (kMaxJitterMs + 1U);
  }

  void enterWaiting(std::uint32_t nowMs) noexcept {
    const std::uint32_t base = baseBackoffMs(attempt_);
    currentWaitMs_ = base + nextJitterMs();
    if (attempt_ < 3U) {
      ++attempt_;
    }
    state_ = State::Waiting;
    stateEnteredMs_ = nowMs;
  }

  std::uint32_t connectTimeoutMs_{kDefaultConnectTimeoutMs};
  std::uint32_t rngState_{kDefaultRngSeed};
  State state_{State::Idle};
  std::uint32_t attempt_{0};
  std::uint32_t stateEnteredMs_{0};
  std::uint32_t currentWaitMs_{0};
};

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_WIFI_RETRY_H
