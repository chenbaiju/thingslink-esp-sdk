#include "ThingsLink.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>

namespace {

int gPassed = 0;
int gFailed = 0;

void checkImpl(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::fprintf(stderr, "FAIL test_time_sync.cpp:%d: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

using namespace thingslink::esp;

DownlinkMessage makeTimeReply(const RoutingIdentity& id,
                              std::string_view nonce,
                              std::uint64_t serverTimeMs) {
  DownlinkMessage dl;
  const std::string topic =
      "tc/v1/" + std::string(id.projectCode) + "/" + std::string(id.deviceKey) + "/down/time/reply";
  const std::string body = "{\"requestId\":\"" + std::string(nonce) +
                           "\",\"serverTimeMs\":" + std::to_string(serverTimeMs) +
                           ",\"resolutionMs\":1}";
  const Error err = parseDownlink(id, topic, body, dl);
  CHECK(err == Error::Ok);
  return dl;
}

void testInitialAndNormalSync() {
  const RoutingIdentity id{"proj_1", "dev_01"};
  ThingsLinkTimeSync sync;
  TimeEstimate est{};
  OutboundMessage out;

  CHECK(!sync.isPending());
  CHECK(!sync.isSynced(1000));
  CHECK(sync.needsSync(1000));
  CHECK(!sync.estimateUtc(1000, est));
  CHECK(est.midpointMs == 0 && est.uncertaintyMs == 0);

  // Invalid routing identity rejected cleanly.
  const std::uint8_t entropy1[16] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                                     0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f};
  CHECK(!sync.beginRequest({"bad/proj", "dev_01"}, entropy1, 1000, out));
  CHECK(!sync.isPending());
  CHECK(out.payloadLen == 0);

  // Valid request at t = 1000.
  CHECK(sync.beginRequest(id, entropy1, 1000, out));
  CHECK(sync.isPending());
  CHECK(std::string_view(out.topic) == "tc/v1/proj_1/dev_01/up/time/request");
  const char* expectedNonce1 = "101112131415161718191a1b1c1d1e1f";
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"requestId\":\"") + expectedNonce1 + "\"}");

  // Cooldown / in-flight rejects immediate duplicate request.
  CHECK(!sync.beginRequest(id, entropy1, 1500, out));
  CHECK(out.payloadLen == 0);
  CHECK(sync.isPending());

  // Accept reply at t = 1121 (odd RTT = 121ms).
  // midpoint = serverTimeMs + 121/2 = serverTimeMs + 60
  // uncertainty = (121 + 1)/2 + 1 = 62
  const std::uint64_t serverMs = 1788165000000ULL;
  DownlinkMessage reply = makeTimeReply(id, expectedNonce1, serverMs);
  CHECK(sync.acceptReply(reply, 1121));
  CHECK(!sync.isPending());
  CHECK(sync.isSynced(1121));
  CHECK(!sync.needsSync(1121));
  CHECK(sync.estimateUtc(1121, est));
  CHECK(est.midpointMs == serverMs + 60ULL);
  CHECK(est.uncertaintyMs == 62ULL);

  // Monotonic advancement.
  CHECK(sync.estimateUtc(11121, est));
  CHECK(est.midpointMs == serverMs + 60ULL + 10000ULL);
  CHECK(est.uncertaintyMs == 62ULL);

  // Monotonic clock regression on estimateUtc rejected.
  CHECK(!sync.estimateUtc(1120, est));
  CHECK(est.midpointMs == 0 && est.uncertaintyMs == 0);

  // Replay of already-consumed reply rejected.
  CHECK(!sync.acceptReply(reply, 1130));
}

void testLeaseThresholdAndExpiry() {
  const RoutingIdentity id{"proj_1", "dev_01"};
  ThingsLinkTimeSync sync;  // leaseTtlMs = 600000 -> 1/5 = 120000
  OutboundMessage out;
  std::array<std::uint8_t, 16> entropy{};
  entropy[0] = 0xAB;
  CHECK(sync.beginRequest(id, entropy, 5000, out));

  const std::string nonce = "ab000000000000000000000000000000";
  DownlinkMessage reply = makeTimeReply(id, nonce, 1788165000000ULL);
  CHECK(sync.acceptReply(reply, 5100));  // even RTT = 100 -> midpoint +50, uncertainty 51

  TimeEstimate est{};
  CHECK(sync.estimateUtc(5100, est));
  CHECK(est.midpointMs == 1788165000050ULL);
  CHECK(est.uncertaintyMs == 51ULL);

  // Remaining == 120000 (exact 1/5): does not need sync yet.
  CHECK(sync.isSynced(5100 + 480000));
  CHECK(!sync.needsSync(5100 + 480000));

  // Remaining == 119999 (< 1/5): needs sync.
  CHECK(sync.isSynced(5100 + 480001));
  CHECK(sync.needsSync(5100 + 480001));

  // Exact lease boundary (elapsed == 600000): still synced.
  CHECK(sync.isSynced(5100 + 600000));
  CHECK(sync.estimateUtc(5100 + 600000, est));
  CHECK(est.midpointMs == 1788165000050ULL + 600000ULL);

  // Past lease expiry (elapsed == 600001): expired.
  CHECK(!sync.isSynced(5100 + 600001));
  CHECK(sync.needsSync(5100 + 600001));
  CHECK(!sync.estimateUtc(5100 + 600001, est));

  // Verify nowMs == 0 initial request works and non-multiple-of-5 lease threshold (1003 / 5 = 200.6).
  ThingsLinkTimeSync shortSync(2000, 1003, 2000);
  CHECK(shortSync.beginRequest(id, entropy, 0, out));
  CHECK(shortSync.acceptReply(reply, 10));
  CHECK(!shortSync.needsSync(10 + 802));  // remaining = 201 >= 200.6
  CHECK(shortSync.needsSync(10 + 803));   // remaining = 200 < 200.6
}

void testRejectionsAndDisconnectSemantics() {
  const RoutingIdentity id{"proj_1", "dev_01"};
  ThingsLinkTimeSync sync;
  OutboundMessage out;
  TimeEstimate est{};

  // Establish initial valid lease at t = 1000..1020.
  const std::uint8_t e1[16] = {1};
  CHECK(sync.beginRequest(id, e1, 1000, out));
  const std::string n1 = "01000000000000000000000000000000";
  CHECK(sync.acceptReply(makeTimeReply(id, n1, 1788165000000ULL), 1020));
  CHECK(sync.isSynced(1020));

  // Start a second request after cooldown at t = 4000.
  const std::uint8_t e2[16] = {2};
  CHECK(sync.beginRequest(id, e2, 4000, out));
  const std::string n2 = "02000000000000000000000000000000";

  // Wrong nonce rejected AND leaves pending intact.
  CHECK(!sync.acceptReply(makeTimeReply(id, n1, 1788166000000ULL), 4050));
  CHECK(sync.isPending());

  // Wrong downlink kind rejected AND leaves pending intact.
  DownlinkMessage cmdDl;
  cmdDl.kind = DownlinkKind::Command;
  std::memcpy(cmdDl.requestId, n2.data(), 32);
  CHECK(!sync.acceptReply(cmdDl, 4050));
  CHECK(sync.isPending());

  // RTT > maxRttMs (2001ms) rejected, consumes nonce, preserves old valid lease!
  CHECK(!sync.acceptReply(makeTimeReply(id, n2, 1788166000000ULL), 6001));
  CHECK(!sync.isPending());
  CHECK(sync.estimateUtc(6001, est));
  CHECK(est.midpointMs == 1788165000010ULL + (6001ULL - 1020ULL));

  // Monotonic clock regression (nowMs < sentMs) rejected, consumes nonce, preserves old lease!
  const std::uint8_t e3[16] = {3};
  CHECK(sync.beginRequest(id, e3, 7000, out));
  const std::string n3 = "03000000000000000000000000000000";
  CHECK(!sync.acceptReply(makeTimeReply(id, n3, 1788166000000ULL), 6999));
  CHECK(!sync.isPending());
  CHECK(sync.estimateUtc(7000, est));
  CHECK(est.midpointMs == 1788165000010ULL + (7000ULL - 1020ULL));

  // Implausible serverTimeMs rejected and preserves old lease.
  const std::uint8_t e4[16] = {4};
  CHECK(sync.beginRequest(id, e4, 10000, out));
  DownlinkMessage badTimeDl;
  badTimeDl.kind = DownlinkKind::TimeReply;
  badTimeDl.serverTimeMs = kMinPlausibleUtcMs - 1ULL;
  std::memcpy(badTimeDl.requestId, "04000000000000000000000000000000", 33);
  CHECK(!sync.acceptReply(badTimeDl, 10050));
  CHECK(!sync.isPending());
  CHECK(sync.isSynced(10050));

  // onDisconnect clears pending request but preserves valid lease.
  const std::uint8_t e5[16] = {5};
  CHECK(sync.beginRequest(id, e5, 13000, out));
  CHECK(sync.isPending());
  sync.onDisconnect();
  CHECK(!sync.isPending());
  CHECK(!sync.acceptReply(makeTimeReply(id, "05000000000000000000000000000000", 1788167000000ULL), 13050));
  CHECK(sync.isSynced(13050));
  CHECK(sync.estimateUtc(13050, est));
  CHECK(est.midpointMs == 1788165000010ULL + (13050ULL - 1020ULL));

  // reset clears everything including lease and cooldown.
  sync.reset();
  CHECK(!sync.isPending());
  CHECK(!sync.isSynced(13050));
  CHECK(sync.needsSync(13050));
  CHECK(sync.beginRequest(id, e5, 13050, out));
}

void testExtremeUnsignedOverflowBounds() {
  const RoutingIdentity id{"proj_1", "dev_01"};
  constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();
  constexpr std::uint64_t kMaxSpan = kMaxPlausibleUtcMs - kMinPlausibleUtcMs;
  OutboundMessage out;
  TimeEstimate est{};

  // Extreme maxRttMs = UINT64_MAX: rtt = UINT64_MAX must be rejected without overflow.
  ThingsLinkTimeSync extremeRtt(kMaxU64, kMaxU64, 0);
  const std::uint8_t e1[16] = {0xaa};
  CHECK(extremeRtt.beginRequest(id, e1, 0, out));
  const std::string n1 = "aa000000000000000000000000000000";
  CHECK(!extremeRtt.acceptReply(makeTimeReply(id, n1, kMaxPlausibleUtcMs), kMaxU64));
  CHECK(!extremeRtt.isSynced(kMaxU64));

  // rtt = kMaxSpan + 1 must also be rejected safely.
  const std::uint8_t e2[16] = {0xbb};
  CHECK(extremeRtt.beginRequest(id, e2, 10, out));
  const std::string n2 = "bb000000000000000000000000000000";
  CHECK(!extremeRtt.acceptReply(makeTimeReply(id, n2, kMinPlausibleUtcMs), 10ULL + kMaxSpan + 1ULL));
  CHECK(!extremeRtt.isSynced(10ULL + kMaxSpan + 1ULL));

  // Valid normal RTT under maxRttMs = UINT64_MAX, leaseTtlMs = UINT64_MAX.
  const std::uint8_t e3[16] = {0xcc};
  CHECK(extremeRtt.beginRequest(id, e3, 100, out));
  const std::string n3 = "cc000000000000000000000000000000";
  CHECK(extremeRtt.acceptReply(makeTimeReply(id, n3, 1788165000000ULL), 201));  // odd rtt = 101
  CHECK(extremeRtt.estimateUtc(201, est));
  CHECK(est.midpointMs == 1788165000050ULL);
  CHECK(est.uncertaintyMs == 52ULL);

  // estimateUtc must reject elapsed that would overflow midpointMs + elapsed, and accept exact max.
  const std::uint64_t maxSafeElapsed = kMaxU64 - est.midpointMs;
  const std::uint64_t maxSafeNow = 201ULL + maxSafeElapsed;
  CHECK(extremeRtt.estimateUtc(maxSafeNow, est));
  CHECK(est.midpointMs == kMaxU64);
  CHECK(est.uncertaintyMs == 52ULL);

  CHECK(!extremeRtt.estimateUtc(maxSafeNow + 1ULL, est));
  CHECK(est.midpointMs == 0 && est.uncertaintyMs == 0);
  CHECK(!extremeRtt.estimateUtc(kMaxU64, est));
  CHECK(est.midpointMs == 0 && est.uncertaintyMs == 0);
  // needsSync must not overflow on leaseTtlMs = UINT64_MAX.
  CHECK(!extremeRtt.needsSync(201ULL));
  CHECK(extremeRtt.needsSync(kMaxU64));
}

}  // namespace

int main() {
  testInitialAndNormalSync();
  testLeaseThresholdAndExpiry();
  testRejectionsAndDisconnectSemantics();
  testExtremeUnsignedOverflowBounds();

  std::printf("[SUITE] test_time_sync: passed=%d failed=%d\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
