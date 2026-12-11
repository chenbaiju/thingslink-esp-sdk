#include "ThingsLink.h"

#include <cstdio>
#include <cstdint>

namespace {

int gPassed = 0;
int gFailed = 0;

void checkImpl(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::fprintf(stderr, "FAIL test_wifi_retry.cpp:%d: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

using namespace thingslink::esp;

void testBackoffSequenceAndReset() {
  constexpr std::uint32_t kTimeout = 10000U;
  ThingsLinkWiFiRetry retry(kTimeout, 0x12345678U);

  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Idle);
  CHECK(retry.attemptCount() == 0U);

  // First tick starts connecting immediately.
  std::uint32_t now = 1000U;
  CHECK(retry.tick(now, false) == ThingsLinkWiFiRetry::Action::Connect);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Connecting);

  // Before timeout: None.
  CHECK(retry.tick(now + kTimeout - 1U, false) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Connecting);

  const std::uint32_t expectedBases[5] = {5000U, 10000U, 20000U, 30000U, 30000U};
  std::uint32_t jitters[5]{};

  for (int i = 0; i < 5; ++i) {
    now += kTimeout;
    CHECK(retry.tick(now, false) == ThingsLinkWiFiRetry::Action::Disconnect);
    CHECK(retry.state() == ThingsLinkWiFiRetry::State::Waiting);

    const std::uint32_t wait = retry.currentWaitMs();
    CHECK(wait >= expectedBases[i]);
    CHECK(wait <= expectedBases[i] + 1000U);
    jitters[i] = wait - expectedBases[i];

    // Just before wait expires: None.
    CHECK(retry.tick(now + wait - 1U, false) == ThingsLinkWiFiRetry::Action::None);
    CHECK(retry.state() == ThingsLinkWiFiRetry::State::Waiting);

    // At wait expiry: Connect again.
    now += wait;
    CHECK(retry.tick(now, false) == ThingsLinkWiFiRetry::Action::Connect);
    CHECK(retry.state() == ThingsLinkWiFiRetry::State::Connecting);
  }

  // Verify xorshift32 jitter is not constant.
  bool jitterVaried = false;
  for (int i = 1; i < 5; ++i) {
    if (jitters[i] != jitters[0]) {
      jitterVaried = true;
      break;
    }
  }
  CHECK(jitterVaried);

  // Connecting succeeds -> Online and resets backoff.
  now += 250U;
  CHECK(retry.tick(now, true) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Online);
  CHECK(retry.attemptCount() == 0U);
  CHECK(retry.currentWaitMs() == 0U);

  // Subsequent Wi-Fi drop starts back at initial 5000..6000ms backoff.
  now += 5000U;
  CHECK(retry.tick(now, false) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Waiting);
  const std::uint32_t firstWaitAfterOnline = retry.currentWaitMs();
  CHECK(firstWaitAfterOnline >= 5000U && firstWaitAfterOnline <= 6000U);

  now += firstWaitAfterOnline;
  CHECK(retry.tick(now, false) == ThingsLinkWiFiRetry::Action::Connect);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Connecting);

  // Explicit onConnectFailed enters Waiting with next step (10000..11000ms).
  now += 100U;
  retry.onConnectFailed(now);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Waiting);
  CHECK(retry.currentWaitMs() >= 10000U && retry.currentWaitMs() <= 11000U);

  // reset() returns to Idle with attempt 0.
  retry.reset();
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Idle);
  CHECK(retry.attemptCount() == 0U);
}

void testUint32Wraparound() {
  constexpr std::uint32_t kTimeout = 15000U;
  ThingsLinkWiFiRetry retry(kTimeout, 0U);  // Zero seed must auto-fallback safely.

  // Start connecting 4096ms before 32-bit wraparound.
  const std::uint32_t connectStart = 0xFFFFF000U;
  CHECK(retry.tick(connectStart, false) == ThingsLinkWiFiRetry::Action::Connect);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Connecting);

  // At 0xFFFFFFFF (elapsed = 4095 < 15000): still Connecting.
  CHECK(retry.tick(0xFFFFFFFFU, false) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Connecting);

  // Cross wraparound to 0x00000000 (elapsed = 4096 < 15000): still Connecting.
  CHECK(retry.tick(0x00000000U, false) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Connecting);

  // 1 ms before timeout across wrap: connectStart + 14999 (mod 2^32).
  const std::uint32_t beforeTimeout = static_cast<std::uint32_t>(connectStart + kTimeout - 1U);
  CHECK(retry.tick(beforeTimeout, false) == ThingsLinkWiFiRetry::Action::None);

  // Exact timeout across wrap: triggers Disconnect and enters Waiting.
  const std::uint32_t atTimeout = static_cast<std::uint32_t>(connectStart + kTimeout);
  CHECK(retry.tick(atTimeout, false) == ThingsLinkWiFiRetry::Action::Disconnect);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Waiting);
  const std::uint32_t wait1 = retry.currentWaitMs();
  CHECK(wait1 >= 5000U && wait1 <= 6000U);

  // Now test Waiting across wraparound directly: Online -> drop at 0xFFFFFC00 (1024ms before wrap).
  CHECK(retry.tick(0xFFFFFB00U, true) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Online);

  const std::uint32_t dropTime = 0xFFFFFC00U;
  CHECK(retry.tick(dropTime, false) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Waiting);
  const std::uint32_t wait2 = retry.currentWaitMs();
  CHECK(wait2 >= 5000U && wait2 <= 6000U);

  // Across wraparound at 0xFFFFFFFF and 0x00000000: still Waiting.
  CHECK(retry.tick(0xFFFFFFFFU, false) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.tick(0x00000000U, false) == ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.tick(static_cast<std::uint32_t>(dropTime + wait2 - 1U), false) ==
        ThingsLinkWiFiRetry::Action::None);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Waiting);

  // Exact expiry across wraparound: transitions to Connecting with Action::Connect.
  CHECK(retry.tick(static_cast<std::uint32_t>(dropTime + wait2), false) ==
        ThingsLinkWiFiRetry::Action::Connect);
  CHECK(retry.state() == ThingsLinkWiFiRetry::State::Connecting);
}

}  // namespace

int main() {
  testBackoffSequenceAndReset();
  testUint32Wraparound();

  std::printf("[SUITE] test_wifi_retry: passed=%d failed=%d\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
