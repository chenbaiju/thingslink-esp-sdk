#include "ThingsLink.h"

#include <array>
#include <cstdio>
#include <cstring>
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
    std::fprintf(stderr, "FAIL test_protocol.cpp:%d: %s\n", line, expr);
  }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

using namespace thingslink::esp;

constexpr char kValidUuid7A[] = "01993c89-7b21-7a31-8f90-aabbccddeeff";
constexpr char kValidUuid7B[] = "01993c89-8a10-7b20-91aa-aabbccddeeff";
constexpr char kValidUuid4A[] = "550e8400-e29b-41d4-a716-446655440000";
constexpr char kValidUuid4B[] = "f47ac10b-58cc-4372-a567-0e02b2c3d479";
constexpr char kValidHex32[] = "0123456789abcdef0123456789abcdef";
constexpr std::uint64_t kSampleUtcMs = 1788165000123ULL;  // 2026-08-31T08:30:00.123Z

void testParseProjectKey() {
  char out[65]{};
  // 42 'A's + 'A' (0 -> low 2 bits 00): canonical 32-byte all-zero secret.
  const std::string validSecret0(43, 'A');
  const std::string validKey = "tlp1.proj_1-A." + validSecret0;
  CHECK(parseProjectKey(validKey, out, sizeof(out)) == Error::Ok);
  CHECK(std::string_view(out) == "proj_1-A");

  // Other canonical last chars (low 2 bits == 0: 'E'=4, 'I'=8, '4'=56, '8'=60).
  const std::string validSecretE = std::string(42, 'z') + "E";
  CHECK(parseProjectKey("tlp1.p." + validSecretE, out, sizeof(out)) == Error::Ok);
  CHECK(std::string_view(out) == "p");

  const std::string validSecret8 = std::string(42, '-') + "8";
  const std::string maxProj(64, 'a');
  CHECK(parseProjectKey("tlp1." + maxProj + "." + validSecret8, out, sizeof(out)) == Error::Ok);
  CHECK(std::string_view(out) == maxProj);

  // Buffer too small (must clear buffer).
  char tiny[4] = {'x', 'y', 'z', '\0'};
  CHECK(parseProjectKey(validKey, tiny, sizeof(tiny)) == Error::BufferTooSmall);
  CHECK(tiny[0] == '\0');
  CHECK(parseProjectKey(validKey, nullptr, 65) == Error::BufferTooSmall);

  // Non-canonical Base64URL trailing bits (low 2 bits != 0: 'B'=1, 'C'=2, 'D'=3, '_'=63).
  out[0] = 'X';
  CHECK(parseProjectKey("tlp1.proj." + std::string(42, 'A') + "B", out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(out[0] == '\0');
  CHECK(parseProjectKey("tlp1.proj." + std::string(42, 'A') + "C", out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1.proj." + std::string(42, 'A') + "D", out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1.proj." + std::string(42, 'A') + "_", out, sizeof(out)) ==
        Error::InvalidCredentials);

  // Wrong prefix, bad chars, bad lengths, bad projectCode.
  CHECK(parseProjectKey("tlp2.proj." + validSecret0, out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1.."+ validSecret0, out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1._proj." + validSecret0, out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1.proj.sub." + validSecret0, out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1.proj." + std::string(42, 'A') + "=", out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1.proj." + std::string(42, 'A') + "+", out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1.proj." + std::string(42, 'A') + "/", out, sizeof(out)) ==
        Error::InvalidCredentials);
  CHECK(parseProjectKey("tlp1.p." + std::string(42, 'A'), out, sizeof(out)) ==
        Error::InvalidCredentials);  // len 49 < 50
  CHECK(parseProjectKey("tlp1." + std::string(65, 'a') + "." + validSecret0, out, sizeof(out)) ==
        Error::InvalidCredentials);  // len 114 > 113
}

void testIdentifiersAndValidators() {
  // isValidIdentifier
  CHECK(isValidIdentifier("a"));
  CHECK(isValidIdentifier("0_a-Z9"));
  CHECK(isValidIdentifier(std::string(64, 'A')));
  CHECK(!isValidIdentifier(""));
  CHECK(!isValidIdentifier("_leading"));
  CHECK(!isValidIdentifier("-leading"));
  CHECK(!isValidIdentifier("a/b"));
  CHECK(!isValidIdentifier("a+b"));
  CHECK(!isValidIdentifier("a#b"));
  CHECK(!isValidIdentifier("a.b"));
  CHECK(!isValidIdentifier(std::string(65, 'A')));

  // isValidPropertyKey
  CHECK(isValidPropertyKey("_temp"));
  CHECK(isValidPropertyKey("-flag"));
  CHECK(isValidPropertyKey("Temp_01-a"));
  CHECK(isValidPropertyKey(std::string(64, '_')));
  CHECK(!isValidPropertyKey(""));
  CHECK(!isValidPropertyKey("temp.1"));
  CHECK(!isValidPropertyKey("temp 1"));
  CHECK(!isValidPropertyKey(std::string(65, 'a')));

  // isValidProductIdentifier
  CHECK(isValidProductIdentifier("a.b"));
  CHECK(isValidProductIdentifier("acme.thermostat-v1"));
  CHECK(isValidProductIdentifier("com.thingslink.esp32-s3.v2"));
  CHECK(isValidProductIdentifier(std::string(63, 'a') + "." + std::string(64, 'b')));  // 128
  CHECK(!isValidProductIdentifier("ab"));
  CHECK(!isValidProductIdentifier("single"));
  CHECK(!isValidProductIdentifier(".a.b"));
  CHECK(!isValidProductIdentifier("a.b."));
  CHECK(!isValidProductIdentifier("a..b"));
  CHECK(!isValidProductIdentifier("Acme.sensor"));
  CHECK(!isValidProductIdentifier("acme.sensor_1"));
  CHECK(!isValidProductIdentifier(std::string(64, 'a') + "." + std::string(64, 'b')));  // 129

  // isValidDataStreamSuffix
  CHECK(isValidDataStreamSuffix("raw"));
  CHECK(isValidDataStreamSuffix("s1/s2/s3/s4/s5/s6/s7"));
  CHECK(isValidDataStreamSuffix("_a/-b/c_1"));
  // Max logical length "data/" (5) + 251 = 256: 3*64 + 3 slashes + 56 = 251.
  const std::string maxSuffix = std::string(64, 'a') + "/" + std::string(64, 'b') + "/" +
                                std::string(64, 'c') + "/" + std::string(56, 'd');
  CHECK(maxSuffix.size() == 251);
  CHECK(isValidDataStreamSuffix(maxSuffix));
  CHECK(!isValidDataStreamSuffix(maxSuffix + "e"));  // 5 + 252 = 257 > 256
  CHECK(!isValidDataStreamSuffix(""));
  CHECK(!isValidDataStreamSuffix("/a"));
  CHECK(!isValidDataStreamSuffix("a/"));
  CHECK(!isValidDataStreamSuffix("a//b"));
  CHECK(!isValidDataStreamSuffix("a/+/b"));
  CHECK(!isValidDataStreamSuffix("a/#"));
  CHECK(!isValidDataStreamSuffix("1/2/3/4/5/6/7/8"));  // 8 segments
  CHECK(!isValidDataStreamSuffix(std::string(65, 'a')));

  // isValidAccessToken
  CHECK(isValidAccessToken(std::string(64, 'a')));
  CHECK(isValidAccessToken("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
  CHECK(!isValidAccessToken(std::string(63, 'a')));
  CHECK(!isValidAccessToken(std::string(65, 'a')));
  CHECK(!isValidAccessToken(std::string(63, 'a') + "A"));
  CHECK(!isValidAccessToken(std::string(63, 'a') + "g"));

  // isValidModelVersion
  CHECK(isValidModelVersion("0.0.0", kMaxPropertyModelVersionPart));
  CHECK(isValidModelVersion("1.2.3", kMaxPropertyModelVersionPart));
  CHECK(isValidModelVersion("2147483647.0.1", kMaxPropertyModelVersionPart));
  CHECK(!isValidModelVersion("2147483648.0.0", kMaxPropertyModelVersionPart));
  CHECK(isValidModelVersion("65535.65535.65535", kMaxEventModelVersionPart));
  CHECK(!isValidModelVersion("65536.0.0", kMaxEventModelVersionPart));
  CHECK(!isValidModelVersion("01.0.0", kMaxPropertyModelVersionPart));
  CHECK(!isValidModelVersion("1.02.0", kMaxPropertyModelVersionPart));
  CHECK(!isValidModelVersion("1.2.03", kMaxPropertyModelVersionPart));
  CHECK(!isValidModelVersion("1.2", kMaxPropertyModelVersionPart));
  CHECK(!isValidModelVersion("1.2.3.4", kMaxPropertyModelVersionPart));
  CHECK(!isValidModelVersion("1.2.", kMaxPropertyModelVersionPart));
  CHECK(!isValidModelVersion(".1.2", kMaxPropertyModelVersionPart));
  CHECK(!isValidModelVersion("", kMaxPropertyModelVersionPart));
}

void testUuidAndHexFormatters() {
  std::uint8_t e10Zero[10]{};
  std::uint8_t e10Ones[10]{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  char uuid[37]{};

  CHECK(formatUuidV7(kSampleUtcMs, true, e10Zero, uuid) == Error::Ok);
  CHECK(isValidUuidV7(uuid));
  CHECK(!isValidUuidV4(uuid));
  CHECK(uuid[14] == '7');
  CHECK(uuid[19] == '8');

  CHECK(formatUuidV7(kSampleUtcMs, true, e10Ones, uuid) == Error::Ok);
  CHECK(isValidUuidV7(uuid));
  CHECK(uuid[14] == '7');
  CHECK(uuid[19] == 'b');

  // std::array overload
  std::array<std::uint8_t, 10> e10Arr{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  CHECK(formatUuidV7(kSampleUtcMs, true, e10Arr, uuid) == Error::Ok);
  CHECK(isValidUuidV7(uuid));

  // Untrusted clock and out-of-range UTC must fail and clear output.
  CHECK(formatUuidV7(kSampleUtcMs, false, e10Zero, uuid) == Error::ClockUntrusted);
  CHECK(uuid[0] == '\0');
  CHECK(formatUuidV7(kMinPlausibleUtcMs - 1ULL, true, e10Zero, uuid) == Error::ClockUntrusted);
  CHECK(uuid[0] == '\0');
  CHECK(formatUuidV7(kMaxPlausibleUtcMs + 1ULL, true, e10Zero, uuid) == Error::ClockUntrusted);
  CHECK(uuid[0] == '\0');

  // UUIDv4 and Hex32
  std::uint8_t e16Zero[16]{};
  std::uint8_t e16Ones[16]{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                           0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  formatUuidV4(e16Zero, uuid);
  CHECK(isValidUuidV4(uuid));
  CHECK(!isValidUuidV7(uuid));
  CHECK(uuid[14] == '4');
  CHECK(uuid[19] == '8');

  formatUuidV4(e16Ones, uuid);
  CHECK(isValidUuidV4(uuid));
  CHECK(uuid[14] == '4');
  CHECK(uuid[19] == 'b');

  char hex32[33]{};
  std::array<std::uint8_t, 16> e16Seq{0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
                                      0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10};
  formatHex32(e16Seq, hex32);
  CHECK(isValidHex32(hex32));
  CHECK(std::string_view(hex32) == "0123456789abcdeffedcba9876543210");

  // Negative UUID / Hex32 validation
  CHECK(!isValidUuidV7(kValidUuid4A));
  CHECK(!isValidUuidV7("01993C89-7b21-7a31-8f90-aabbccddeeff"));  // uppercase
  CHECK(!isValidUuidV7("01993c89-7b21-7a31-7f90-aabbccddeeff"));  // wrong variant '7'
  CHECK(!isValidUuidV7("01993c89-7b21-7a31-cf90-aabbccddeeff"));  // wrong variant 'c'
  CHECK(!isValidUuidV7("01993c89_7b21-7a31-8f90-aabbccddeeff"));  // bad hyphen
  CHECK(!isValidUuidV4(kValidUuid7A));
  CHECK(!isValidHex32("0123456789ABCDEF0123456789abcdef"));  // uppercase
  CHECK(!isValidHex32("0123456789abcdef0123456789abcde"));   // 31 chars
}

void testRfc3339AndMacDerivation() {
  char ts[32]{};
  CHECK(isPlausibleUtcMs(kMinPlausibleUtcMs));
  CHECK(isPlausibleUtcMs(kMaxPlausibleUtcMs));
  CHECK(!isPlausibleUtcMs(kMinPlausibleUtcMs - 1ULL));
  CHECK(!isPlausibleUtcMs(kMaxPlausibleUtcMs + 1ULL));

  CHECK(formatRfc3339Utc(1577836800000ULL, true, ts) == Error::Ok);
  CHECK(std::string_view(ts) == "2020-01-01T00:00:00.000Z");

  // Leap day 2020-02-29
  CHECK(formatRfc3339Utc(1582979696789ULL, true, ts) == Error::Ok);
  CHECK(std::string_view(ts) == "2020-02-29T12:34:56.789Z");

  // Leap day 2024-02-29
  CHECK(formatRfc3339Utc(1709251199001ULL, true, ts) == Error::Ok);
  CHECK(std::string_view(ts) == "2024-02-29T23:59:59.001Z");

  // 2026-08-31T08:30:00.123Z
  CHECK(formatRfc3339Utc(1788165000123ULL, true, ts) == Error::Ok);
  CHECK(std::string_view(ts) == "2026-08-31T08:30:00.123Z");

  // 2026-12-31T23:59:59.999Z
  CHECK(formatRfc3339Utc(1798761599999ULL, true, ts) == Error::Ok);
  CHECK(std::string_view(ts) == "2026-12-31T23:59:59.999Z");

  // Post-2038 (1 second past signed 32-bit time_t overflow)
  CHECK(formatRfc3339Utc(2147483648000ULL, true, ts) == Error::Ok);
  CHECK(std::string_view(ts) == "2038-01-19T03:14:08.000Z");

  // 2050-06-15T12:00:00.000Z
  CHECK(formatRfc3339Utc(2538907200000ULL, true, ts) == Error::Ok);
  CHECK(std::string_view(ts) == "2050-06-15T12:00:00.000Z");

  // Upper bound 2100-01-01T00:00:00.000Z
  CHECK(formatRfc3339Utc(4102444800000ULL, true, ts) == Error::Ok);
  CHECK(std::string_view(ts) == "2100-01-01T00:00:00.000Z");

  // Reject untrusted or out-of-range
  CHECK(formatRfc3339Utc(1788165000123ULL, false, ts) == Error::ClockUntrusted);
  CHECK(ts[0] == '\0');
  CHECK(formatRfc3339Utc(1577836799999ULL, true, ts) == Error::ClockUntrusted);
  CHECK(ts[0] == '\0');
  CHECK(formatRfc3339Utc(4102444800001ULL, true, ts) == Error::ClockUntrusted);
  CHECK(ts[0] == '\0');

  // deriveDeviceKeyFromMac
  const std::uint8_t mac[6] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
  char devKey[65]{};
  CHECK(deriveDeviceKeyFromMac(mac, "esp32", devKey, sizeof(devKey)) == Error::Ok);
  CHECK(std::string_view(devKey) == "esp32_A1B2C3D4E5F6");
  CHECK(isValidIdentifier(devKey));

  CHECK(deriveDeviceKeyFromMac(mac, "esp32-", devKey, sizeof(devKey)) == Error::Ok);
  CHECK(std::string_view(devKey) == "esp32-A1B2C3D4E5F6");

  CHECK(deriveDeviceKeyFromMac(mac, "", devKey, sizeof(devKey)) == Error::InvalidIdentity);
  CHECK(deriveDeviceKeyFromMac(mac, "_esp32", devKey, sizeof(devKey)) == Error::InvalidIdentity);
  CHECK(deriveDeviceKeyFromMac(mac, "esp/32", devKey, sizeof(devKey)) == Error::InvalidIdentity);
  CHECK(deriveDeviceKeyFromMac(mac, std::string(52, 'a'), devKey, sizeof(devKey)) ==
        Error::InvalidIdentity);  // 52 + 1 + 12 = 65 > 64
  CHECK(deriveDeviceKeyFromMac(mac, "esp32", devKey, 10) == Error::BufferTooSmall);
  CHECK(devKey[0] == '\0');
}

void testStrictJsonValidatorAndEscaper() {
  // Valid JSON vectors
  CHECK(validateJson("{}") == Error::Ok);
  CHECK(validateJson("  {\"a\":1,\"b\":[true,false,null,-0,0,9007199254740991,-9007199254740991,1.5e-3],\"c\":\"\\uD83D\\uDE00\\n\\t\\\"\\\\\"} ") == Error::Ok);
  CHECK(validateJson("{\"zh\":\"温度正常\"}") == Error::Ok);

  // Depth == 16 allowed, 17 rejected
  CHECK(validateJson("[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]") == Error::Ok);
  CHECK(validateJson("[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]") == Error::InvalidJson);

  // Nodes == 256 allowed (1 root obj + 1 array + 254 items = 256), 257 rejected
  std::string arr254 = "{\"a\":[";
  for (int i = 0; i < 254; ++i) {
    if (i > 0) arr254.push_back(',');
    arr254.push_back('0');
  }
  arr254 += "]}";
  CHECK(validateJson(arr254) == Error::Ok);

  std::string arr255 = "{\"a\":[";
  for (int i = 0; i < 255; ++i) {
    if (i > 0) arr255.push_back(',');
    arr255.push_back('0');
  }
  arr255 += "]}";
  CHECK(validateJson(arr255) == Error::InvalidJson);

  // Duplicate keys (literal and escaped-equivalent and UTF-8 vs surrogate pair)
  CHECK(validateJson("{\"a\":1,\"a\":2}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":1,\"\\u0061\":2}") == Error::InvalidJson);
  CHECK(validateJson("{\"\\u0041\":1,\"A\":2}") == Error::InvalidJson);
  CHECK(validateJson("{\"/\":1,\"\\/\":2}") == Error::InvalidJson);
  CHECK(validateJson("{\"\xF0\x9F\x98\x80\":1,\"\\uD83D\\uDE00\":2}") == Error::InvalidJson);
  CHECK(validateJson("{\"nested\":{\"k\":1,\"\\u006b\":2}}") == Error::InvalidJson);
  // Same key in different objects is fine.
  CHECK(validateJson("{\"x\":{\"a\":1},\"y\":{\"a\":2}}") == Error::Ok);

  // Stackless sibling-key scanner stress tests: complex prior values with escaped quotes/braces/brackets,
  // nested objects/arrays, fake JSON syntax inside strings, literal & \u-escaped duplicates, and nested
  // child keys sharing parent names (must NOT false-positive).
  CHECK(validateJson("{\"first\":{\"str\":\"a}\\\"b\\\\\\\"[c]\",\"arr\":[1,{\"k\":\"}\"},[true,false,null]]},\"second\":\"plain\",\"first\":2}") == Error::InvalidJson);
  CHECK(validateJson("{\"first\":{\"str\":\"a}\\\"b\\\\\\\"[c]\",\"arr\":[1,{\"k\":\"}\"},[true,false,null]]},\"second\":\"plain\",\"\\u0066irst\":2}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":\"\\\"b\\\":1,{\\\"a\\\":2}\",\"b\":2,\"\\u0061\":3}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":{\"a\":{\"b\":1},\"b\":2},\"b\":{\"a\":3}}") == Error::Ok);
  std::string manySiblings = "{\"k0\":{\"nested\":[{\"x\":\"}\"},\"a\\\"b\"]},";
  for (int i = 1; i < 40; ++i) {
    manySiblings += "\"k" + std::to_string(i) + "\":" + std::to_string(i) + ",";
  }
  CHECK(validateJson(manySiblings + "\"k40\":40}") == Error::Ok);
  CHECK(validateJson(manySiblings + "\"\\u006b0\":99}") == Error::InvalidJson);

  // \u0000 and embedded NUL
  CHECK(validateJson("{\"a\":\"\\u0000\"}") == Error::InvalidJson);
  CHECK(validateJson("{\"\\u0000\":1}") == Error::InvalidJson);
  const char embeddedNul[] = "{\"a\":\"x\0y\"}";
  CHECK(validateJson(std::string_view(embeddedNul, sizeof(embeddedNul) - 1)) == Error::InvalidJson);

  // Surrogates
  CHECK(validateJson("{\"a\":\"\\uD800\"}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":\"\\uDC00\"}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":\"\\uD800\\u0041\"}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":\"\\uDC00\\uD800\"}") == Error::InvalidJson);

  // Invalid UTF-8 (overlong, UTF-8 surrogate, > U+10FFFF, truncated)
  CHECK(validateJson(std::string_view("{\"a\":\"\xC0\xAF\"}", 10)) == Error::InvalidJson);
  CHECK(validateJson(std::string_view("{\"a\":\"\xE0\x80\xAF\"}", 11)) == Error::InvalidJson);
  CHECK(validateJson(std::string_view("{\"a\":\"\xED\xA0\x80\"}", 11)) == Error::InvalidJson);
  CHECK(validateJson(std::string_view("{\"a\":\"\xF4\x90\x80\x80\"}", 12)) == Error::InvalidJson);
  CHECK(validateJson(std::string_view("{\"a\":\"\xE2\x82\"}", 10)) == Error::InvalidJson);

  // Trailing tokens, malformed syntax, unescaped control chars
  CHECK(validateJson("{} {}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":1}x") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":1,}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":\"line1\nline2\"}") == Error::InvalidJson);

  // Invalid / out-of-range numbers
  CHECK(validateJson("{\"a\":01}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":-01}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":1.}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":.5}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":+1}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":1e}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":1e+}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":NaN}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":Infinity}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":1e309}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":9007199254740992}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":-9007199254740992}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":9007199254740991.1}") == Error::InvalidJson);
  CHECK(validateJson("{\"a\":9007199254740991.000}") == Error::Ok);
  CHECK(validateJson("{\"a\":9.007199254740991e15}") == Error::Ok);
  CHECK(validateJson("{\"a\":9.007199254740992e15}") == Error::InvalidJson);

  // Oversized JSON (> 4096)
  const std::string huge = "\"" + std::string(kMaxJsonBytes, 'a') + "\"";
  CHECK(validateJson(huge) == Error::TooLarge);

  // escapeJsonString
  char escBuf[64]{};
  std::size_t escLen = 0;
  const char rawCtrl[] = "a\"b\\c\n\t\r\b\f\x01\x1F";
  CHECK(escapeJsonString(std::string_view(rawCtrl, sizeof(rawCtrl) - 1), escBuf, sizeof(escBuf), &escLen) == Error::Ok);
  CHECK(std::string_view(escBuf, escLen) == "\"a\\\"b\\\\c\\n\\t\\r\\b\\f\\u0001\\u001f\"");
  const char rawNul[] = "a\0b";
  CHECK(escapeJsonString(std::string_view(rawNul, 3), escBuf, sizeof(escBuf), &escLen) == Error::InvalidMessage);
  CHECK(escapeJsonString("hello", escBuf, 4, &escLen) == Error::BufferTooSmall);
}

void testTopicAndClientIdBuilders() {
  const RoutingIdentity id{"proj_1", "dev_01"};
  char buf[kMaxTopicBytes + 1]{};

  CHECK(buildClientId(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tl-esp-proj_1-dev_01");

  CHECK(buildPropertyReportTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/up/property/report");

  CHECK(buildPropertySetTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/down/property/set");

  CHECK(buildPropertySetReplyTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/up/property/set/reply");

  CHECK(buildPropertyGetTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/up/property/get");

  CHECK(buildPropertyGetReplyTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/down/property/get/reply");

  CHECK(buildEventReportTopic(id, "overheat_1", buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/up/event/overheat_1");

  CHECK(buildCommandDownlinkWildcardTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/down/command/+");

  CHECK(buildCommandReplyTopic(id, kValidUuid7A, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) ==
        std::string("tc/v1/proj_1/dev_01/up/command/") + kValidUuid7A + "/reply");

  CHECK(buildDataUplinkTopic(id, "modbus/ch1", buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/up/data/modbus/ch1");

  CHECK(buildDataDownlinkTopic(id, "modbus/ch1", buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/down/data/modbus/ch1");

  CHECK(buildRuntimeLogTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/up/log");

  CHECK(buildTimeRequestTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/up/time/request");

  CHECK(buildTimeReplyTopic(id, buf, sizeof(buf)) == Error::Ok);
  CHECK(std::string_view(buf) == "tc/v1/proj_1/dev_01/down/time/reply");

  // Wildcard / slash / empty injection rejection
  CHECK(buildPropertyReportTopic({"proj/1", "dev_01"}, buf, sizeof(buf)) == Error::InvalidIdentity);
  CHECK(buildPropertyReportTopic({"proj+", "dev_01"}, buf, sizeof(buf)) == Error::InvalidIdentity);
  CHECK(buildPropertyReportTopic({"proj#", "dev_01"}, buf, sizeof(buf)) == Error::InvalidIdentity);
  CHECK(buildPropertyReportTopic({"", "dev_01"}, buf, sizeof(buf)) == Error::InvalidIdentity);
  CHECK(buildClientId({"proj_1", "dev/01"}, buf, sizeof(buf)) == Error::InvalidIdentity);
  CHECK(buildEventReportTopic(id, "evt/bad", buf, sizeof(buf)) == Error::InvalidTopic);
  CHECK(buildEventReportTopic(id, "+", buf, sizeof(buf)) == Error::InvalidTopic);
  CHECK(buildEventReportTopic(id, "#", buf, sizeof(buf)) == Error::InvalidTopic);
  CHECK(buildEventReportTopic(id, "", buf, sizeof(buf)) == Error::InvalidTopic);
  CHECK(buildCommandReplyTopic(id, kValidUuid4A, buf, sizeof(buf)) == Error::InvalidId);
  CHECK(buildCommandReplyTopic(id, "bad/id", buf, sizeof(buf)) == Error::InvalidId);
  CHECK(buildDataUplinkTopic(id, "a/+/b", buf, sizeof(buf)) == Error::InvalidTopic);
  CHECK(buildDataUplinkTopic(id, "a/#", buf, sizeof(buf)) == Error::InvalidTopic);
  CHECK(buildDataDownlinkTopic(id, "/a", buf, sizeof(buf)) == Error::InvalidTopic);
  CHECK(buildDataDownlinkTopic(id, "a/", buf, sizeof(buf)) == Error::InvalidTopic);
  CHECK(buildDataDownlinkTopic(id, "", buf, sizeof(buf)) == Error::InvalidTopic);

  // Full DATA topic exceeding kMaxTopicBytes (256)
  const std::string longSuffix = std::string(64, 'a') + "/" + std::string(64, 'b') + "/" +
                                 std::string(64, 'c') + "/" + std::string(50, 'd');
  CHECK(isValidDataStreamSuffix(longSuffix));
  CHECK(buildDataUplinkTopic(id, longSuffix, buf, sizeof(buf)) == Error::TooLarge);

  // Small output buffer
  char small[8]{};
  CHECK(buildRuntimeLogTopic(id, small, sizeof(small)) == Error::BufferTooSmall);
  CHECK(small[0] == '\0');
}

void testUplinkEncoders() {
  const RoutingIdentity id{"proj_1", "dev_01"};
  OutboundMessage out;

  // 1. PropertyReport (without and with modelVersion)
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true,
                             " { \"temperature\" : 23.5 , \"online\" : true } ", "", out) == Error::Ok);
  CHECK(std::string_view(out.topic) == "tc/v1/proj_1/dev_01/up/property/report");
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"messageId\":\"") + kValidUuid7A +
            "\",\"occurredAt\":\"2026-08-31T08:30:00.123Z\",\"payload\":{\"temperature\":23.5,\"online\":true}}");
  CHECK(out.qos == 1 && !out.retained);
  CHECK(validateJson(std::string_view(out.payload, out.payloadLen)) == Error::Ok);

  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true,
                             "{\"temp\":20}", "1.2.3", out) == Error::Ok);
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"messageId\":\"") + kValidUuid7A +
            "\",\"occurredAt\":\"2026-08-31T08:30:00.123Z\",\"modelVersion\":\"1.2.3\",\"payload\":{\"temp\":20}}");

  // Escaped valid property key normalizes cleanly on output.
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true,
                             "{\"\\u0074emp\":21}", "", out) == Error::Ok);
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"messageId\":\"") + kValidUuid7A +
            "\",\"occurredAt\":\"2026-08-31T08:30:00.123Z\",\"payload\":{\"temp\":21}}");

  // Negative PropertyReport cases must clear OutboundMessage
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true, "{}", "", out) == Error::InvalidJson);
  CHECK(out.topic[0] == '\0' && out.payload[0] == '\0' && out.payloadLen == 0);
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true, "[1]", "", out) == Error::InvalidJson);
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true, "{\"bad.key\":1}", "", out) == Error::InvalidJson);
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true, "{\"a\":1,\"\\u0061\":2}", "", out) == Error::InvalidJson);
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true, "{\"a\":1}", "01.0.0", out) == Error::InvalidVersion);
  CHECK(encodePropertyReport(id, kValidUuid4A, kSampleUtcMs, true, "{\"a\":1}", "", out) == Error::InvalidId);
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, false, "{\"a\":1}", "", out) == Error::ClockUntrusted);
  // 65 top-level property keys rejected
  std::string prop65 = "{";
  for (int i = 0; i < 65; ++i) {
    if (i > 0) prop65 += ",";
    prop65 += "\"k" + std::to_string(i) + "\":1";
  }
  prop65 += "}";
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true, prop65, "", out) == Error::InvalidJson);
  // Payload fits <= 4096 alone, but wrapped envelope overflows > 4096 -> TooLarge
  const std::string nearlyFull = "{\"a\":\"" + std::string(4050, 'x') + "\"}";
  CHECK(encodePropertyReport(id, kValidUuid7A, kSampleUtcMs, true, nearlyFull, "", out) == Error::TooLarge);
  CHECK(out.topic[0] == '\0' && out.payloadLen == 0);

  // 2. EventReport
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", "{}", out) == Error::Ok);
  CHECK(std::string_view(out.topic) == "tc/v1/proj_1/dev_01/up/event/overheat");
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"messageId\":\"") + kValidUuid7A +
            "\",\"modelVersion\":\"1.0.0\",\"occurredAt\":\"2026-08-31T08:30:00.123Z\",\"params\":{}}");

  // EventReport: depth 8 allowed, 256-item array allowed
  const std::string depth8 = "{\"k1\":{\"k2\":{\"k3\":{\"k4\":{\"k5\":{\"k6\":{\"k7\":{\"k8\":1}}}}}}}}";
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "65535.0.0", depth8, out) == Error::Ok);
  std::string evArr256 = "{\"arr\":[";
  for (int i = 0; i < 256; ++i) {
    if (i > 0) evArr256.push_back(',');
    evArr256.push_back('1');
  }
  evArr256 += "]}";
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", evArr256, out) == Error::Ok);

  // EventReport negative: null at any level, depth 9, >256 array, >64 nested obj, >100 top keys, bad version
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", "{\"a\":null}", out) == Error::InvalidJson);
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", "{\"a\":{\"b\":null}}", out) == Error::InvalidJson);
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", "{\"a\":[1,null]}", out) == Error::InvalidJson);
  const std::string depth9 = "{\"k1\":{\"k2\":{\"k3\":{\"k4\":{\"k5\":{\"k6\":{\"k7\":{\"k8\":{\"k9\":1}}}}}}}}}";
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", depth9, out) == Error::InvalidJson);
  std::string evArr257 = "{\"arr\":[";
  for (int i = 0; i < 257; ++i) {
    if (i > 0) evArr257.push_back(',');
    evArr257.push_back('1');
  }
  evArr257 += "]}";
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", evArr257, out) == Error::InvalidJson);
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0",
                          std::string("{\"nested\":") + prop65 + "}", out) == Error::InvalidJson);
  std::string ev101 = "{";
  for (int i = 0; i < 101; ++i) {
    if (i > 0) ev101 += ",";
    ev101 += "\"p" + std::to_string(i) + "\":1";
  }
  ev101 += "}";
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", ev101, out) == Error::InvalidJson);
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "1.0.0", "{\"a\":{\"bad.k\":1}}", out) == Error::InvalidJson);
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "", "{}", out) == Error::InvalidVersion);
  CHECK(encodeEventReport(id, "overheat", kValidUuid7A, kSampleUtcMs, true, "65536.0.0", "{}", out) == Error::InvalidVersion);
  CHECK(out.topic[0] == '\0' && out.payloadLen == 0);

  // 3. PropertyGet
  CHECK(encodePropertyGet(id, kValidHex32, nullptr, 0, out) == Error::Ok);
  CHECK(std::string_view(out.topic) == "tc/v1/proj_1/dev_01/up/property/get");
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"requestId\":\"") + kValidHex32 + "\"}");

  const std::string_view getKeys[2] = {"temperature", "humidity"};
  CHECK(encodePropertyGet(id, kValidHex32, getKeys, 2, out) == Error::Ok);
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"requestId\":\"") + kValidHex32 + "\",\"keys\":[\"temperature\",\"humidity\"]}");

  const std::string_view dupKeys[2] = {"temp", "temp"};
  const std::string_view badKeys[1] = {"bad.key"};
  CHECK(encodePropertyGet(id, kValidHex32, dupKeys, 2, out) == Error::InvalidMessage);
  CHECK(encodePropertyGet(id, kValidHex32, badKeys, 1, out) == Error::InvalidMessage);
  CHECK(encodePropertyGet(id, kValidHex32, nullptr, 1, out) == Error::InvalidMessage);
  CHECK(encodePropertyGet(id, "bad-hex", nullptr, 0, out) == Error::InvalidId);

  // 4. CommandReply
  CHECK(encodeCommandReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                           ReplyStatus::Success, "{\"ok\":true}", "", "", out) == Error::Ok);
  CHECK(std::string_view(out.topic) ==
        std::string("tc/v1/proj_1/dev_01/up/command/") + kValidUuid7A + "/reply");
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"messageId\":\"") + kValidUuid7B +
            "\",\"occurredAt\":\"2026-08-31T08:30:00.123Z\",\"status\":\"SUCCESS\",\"output\":{\"ok\":true}}");

  CHECK(encodeCommandReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                           ReplyStatus::Failed, "{}", "E_TIMEOUT", "relay \"1\" failed\nretry", out) == Error::Ok);
  CHECK(validateJson(std::string_view(out.payload, out.payloadLen)) == Error::Ok);
  CHECK(std::string_view(out.payload, out.payloadLen).find("\"errorCode\":\"E_TIMEOUT\"") != std::string_view::npos);
  CHECK(std::string_view(out.payload, out.payloadLen).find("\"message\":\"relay \\\"1\\\" failed\\nretry\"") != std::string_view::npos);

  // Non-FAILED with errorCode/errorMessage rejected
  CHECK(encodeCommandReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                           ReplyStatus::Ack, "{}", "E_CODE", "", out) == Error::InvalidMessage);
  CHECK(encodeCommandReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                           ReplyStatus::Success, "{}", "", "oops", out) == Error::InvalidMessage);
  CHECK(encodeCommandReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                           ReplyStatus::Failed, "{}", std::string(65, 'E'), "", out) == Error::InvalidMessage);
  CHECK(encodeCommandReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                           ReplyStatus::Failed, "{}", "E", std::string(501, 'm'), out) == Error::InvalidMessage);
  CHECK(encodeCommandReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                           ReplyStatus::Success, "[]", "", "", out) == Error::InvalidJson);

  // 5. PropertySetReply
  CHECK(encodePropertySetReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                               ReplyStatus::Ack, "{}", "", "", out) == Error::Ok);
  CHECK(std::string_view(out.topic) == "tc/v1/proj_1/dev_01/up/property/set/reply");
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"messageId\":\"") + kValidUuid7B + "\",\"requestId\":\"" + kValidUuid7A +
            "\",\"occurredAt\":\"2026-08-31T08:30:00.123Z\",\"status\":\"ACK\",\"output\":{}}");
  CHECK(encodePropertySetReply(id, kValidUuid4A, kValidUuid7B, kSampleUtcMs, true,
                               ReplyStatus::Success, "{}", "", "", out) == Error::InvalidId);
  CHECK(encodePropertySetReply(id, kValidUuid7A, kValidUuid7B, kSampleUtcMs, true,
                               ReplyStatus::Success, "{}", "ERR", "", out) == Error::InvalidMessage);

  // 6. TimeRequest
  CHECK(encodeTimeRequest(id, kValidHex32, out) == Error::Ok);
  CHECK(std::string_view(out.topic) == "tc/v1/proj_1/dev_01/up/time/request");
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"requestId\":\"") + kValidHex32 + "\"}");
  CHECK(encodeTimeRequest(id, "not-hex32", out) == Error::InvalidId);

  // 7. RuntimeLog
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, 42, 123456, LogLevel::Info,
                         "mqtt.core-1", "connected\tok\nnext", out) == Error::Ok);
  CHECK(std::string_view(out.topic) == "tc/v1/proj_1/dev_01/up/log");
  CHECK(std::string_view(out.payload, out.payloadLen) ==
        std::string("{\"messageId\":\"") + kValidUuid4A + "\",\"bootId\":\"" + kValidUuid4B +
            "\",\"entries\":[{\"sequence\":\"42\",\"uptimeMs\":\"123456\",\"occurredAt\":null,"
            "\"level\":\"INFO\",\"component\":\"mqtt.core-1\",\"message\":\"connected\\tok\\nnext\"}]}");
  CHECK(validateJson(std::string_view(out.payload, out.payloadLen)) == Error::Ok);

  // UUIDv7 messageId also allowed, bootId must be UUIDv4
  CHECK(encodeRuntimeLog(id, kValidUuid7A, kValidUuid4B, 0, kMaxSignedInt64, LogLevel::Error,
                         "sys", "ok", out) == Error::Ok);
  CHECK(encodeRuntimeLog(id, kValidUuid7A, kValidUuid7B, 0, 1, LogLevel::Warn,
                         "sys", "ok", out) == Error::InvalidId);
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, kMaxSignedInt64 + 1ULL, 1, LogLevel::Debug,
                         "sys", "ok", out) == Error::InvalidMessage);
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, 1, kMaxSignedInt64 + 1ULL, LogLevel::Debug,
                         "sys", "ok", out) == Error::InvalidMessage);
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, 1, 1, LogLevel::Info,
                         "_bad", "ok", out) == Error::InvalidMessage);
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, 1, 1, LogLevel::Info,
                         std::string(33, 'a'), "ok", out) == Error::InvalidMessage);
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, 1, 1, LogLevel::Info,
                         "sys", "", out) == Error::InvalidMessage);
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, 1, 1, LogLevel::Info,
                         "sys", std::string(501, 'x'), out) == Error::InvalidMessage);
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, 1, 1, LogLevel::Info,
                         "sys", "bad\rcarriage", out) == Error::InvalidMessage);
  CHECK(encodeRuntimeLog(id, kValidUuid4A, kValidUuid4B, 1, 1, LogLevel::Info,
                         "sys", "bad\x7f" "del", out) == Error::InvalidMessage);
  CHECK(out.topic[0] == '\0' && out.payloadLen == 0);
}

void testDownlinkParser() {
  const RoutingIdentity id{"proj_1", "dev_01"};
  DownlinkMessage msg;

  // 1. down/time/reply
  const std::string timeTopic = "tc/v1/proj_1/dev_01/down/time/reply";
  const std::string timeBody =
      std::string("{\"requestId\":\"") + kValidHex32 + "\",\"serverTimeMs\":1788165000123,\"resolutionMs\":1}";
  CHECK(parseDownlink(id, timeTopic, timeBody, msg) == Error::Ok);
  CHECK(msg.kind == DownlinkKind::TimeReply);
  CHECK(std::string_view(msg.requestId) == kValidHex32);
  CHECK(msg.serverTimeMs == 1788165000123ULL);
  CHECK(msg.bodyLen == 0);

  // Negative time/reply
  CHECK(parseDownlink(id, timeTopic,
                      std::string("{\"requestId\":\"") + kValidHex32 +
                          "\",\"serverTimeMs\":1788165000123,\"resolutionMs\":1,\"extra\":0}",
                      msg) == Error::InvalidMessage);
  CHECK(msg.requestId[0] == '\0' && msg.serverTimeMs == 0);
  CHECK(parseDownlink(id, timeTopic,
                      std::string("{\"requestId\":\"") + kValidHex32 +
                          "\",\"serverTimeMs\":1788165000123.5,\"resolutionMs\":1}",
                      msg) == Error::InvalidMessage);
  CHECK(parseDownlink(id, timeTopic,
                      std::string("{\"requestId\":\"") + kValidHex32 +
                          "\",\"serverTimeMs\":1788165000123,\"resolutionMs\":2}",
                      msg) == Error::InvalidMessage);
  CHECK(parseDownlink(id, timeTopic,
                      std::string("{\"requestId\":\"") + kValidHex32 +
                          "\",\"serverTimeMs\":1000,\"resolutionMs\":1}",
                      msg) == Error::InvalidMessage);

  // 2. down/command/{commandId}
  const std::string cmdTopic = std::string("tc/v1/proj_1/dev_01/down/command/") + kValidUuid7A;
  const std::string cmdBody =
      "{\"targetDeviceKey\":\"dev_01\",\"commandKey\":\"reboot\",\"input\":{\"delay\":5},\"attempt\":2}";
  CHECK(parseDownlink(id, cmdTopic, cmdBody, msg) == Error::Ok);
  CHECK(msg.kind == DownlinkKind::Command);
  CHECK(std::string_view(msg.requestId) == kValidUuid7A);
  CHECK(std::string_view(msg.commandKey) == "reboot");
  CHECK(msg.attempt == 2U);
  CHECK(std::string_view(msg.body, msg.bodyLen) == "{\"delay\":5}");

  // Negative command
  CHECK(parseDownlink(id, cmdTopic,
                      "{\"targetDeviceKey\":\"other_dev\",\"commandKey\":\"reboot\",\"input\":{}}",
                      msg) == Error::WrongDevice);
  CHECK(msg.requestId[0] == '\0' && msg.commandKey[0] == '\0' && msg.bodyLen == 0);
  CHECK(parseDownlink(id, std::string("tc/v1/proj_1/dev_01/down/command/") + kValidUuid4A,
                      cmdBody, msg) == Error::InvalidId);
  CHECK(parseDownlink(id, cmdTopic,
                      "{\"targetDeviceKey\":\"dev_01\",\"commandKey\":\"bad.key\",\"input\":{}}",
                      msg) == Error::InvalidMessage);
  CHECK(parseDownlink(id, cmdTopic,
                      "{\"targetDeviceKey\":\"dev_01\",\"commandKey\":\"reboot\",\"input\":[]}",
                      msg) == Error::InvalidMessage);
  CHECK(parseDownlink(id, cmdTopic,
                      "{\"targetDeviceKey\":\"dev_01\",\"commandKey\":\"reboot\",\"input\":{},\"attempt\":0}",
                      msg) == Error::InvalidMessage);
  CHECK(parseDownlink(id, cmdTopic,
                      "{\"targetDeviceKey\":\"dev_01\",\"commandKey\":\"reboot\",\"input\":{},\"attempt\":2147483648}",
                      msg) == Error::InvalidMessage);

  // 3. down/property/set
  const std::string setTopic = "tc/v1/proj_1/dev_01/down/property/set";
  const std::string setBody =
      std::string("{\"targetDeviceKey\":\"dev_01\",\"requestId\":\"") + kValidUuid7B +
      "\",\"properties\":{\"samplingInterval\":30},\"attempt\":1}";
  CHECK(parseDownlink(id, setTopic, setBody, msg) == Error::Ok);
  CHECK(msg.kind == DownlinkKind::PropertySet);
  CHECK(std::string_view(msg.requestId) == kValidUuid7B);
  CHECK(msg.attempt == 1U);
  CHECK(std::string_view(msg.body, msg.bodyLen) == "{\"samplingInterval\":30}");

  // Negative property/set
  CHECK(parseDownlink(id, setTopic,
                      std::string("{\"targetDeviceKey\":\"dev_02\",\"requestId\":\"") + kValidUuid7B +
                          "\",\"properties\":{\"a\":1}}",
                      msg) == Error::WrongDevice);
  CHECK(parseDownlink(id, setTopic,
                      std::string("{\"targetDeviceKey\":\"dev_01\",\"requestId\":\"") + kValidUuid7B +
                          "\",\"properties\":{}}",
                      msg) == Error::InvalidMessage);
  CHECK(parseDownlink(id, setTopic,
                      std::string("{\"targetDeviceKey\":\"dev_01\",\"requestId\":\"") + kValidUuid7B +
                          "\",\"properties\":{\"bad.k\":1}}",
                      msg) == Error::InvalidMessage);
  CHECK(parseDownlink(id, setTopic,
                      std::string("{\"targetDeviceKey\":\"dev_01\",\"requestId\":\"") + kValidUuid4A +
                          "\",\"properties\":{\"a\":1}}",
                      msg) == Error::InvalidId);

  // 4. down/property/get/reply
  const std::string getReplyTopic = "tc/v1/proj_1/dev_01/down/property/get/reply";
  const std::string getReplyBody =
      std::string("{\"requestId\":\"") + kValidHex32 + "\",\"properties\":{\"temp\":22.5}}";
  CHECK(parseDownlink(id, getReplyTopic, getReplyBody, msg) == Error::Ok);
  CHECK(msg.kind == DownlinkKind::PropertyGetReply);
  CHECK(std::string_view(msg.requestId) == kValidHex32);
  CHECK(std::string_view(msg.body, msg.bodyLen) == getReplyBody);

  // Without requestId
  const std::string getReplyNoId = "{\"properties\":{\"temp\":22.5}}";
  CHECK(parseDownlink(id, getReplyTopic, getReplyNoId, msg) == Error::Ok);
  CHECK(msg.requestId[0] == '\0');
  CHECK(std::string_view(msg.body, msg.bodyLen) == getReplyNoId);

  // Invalid requestId in down/property/get/reply must be strictly rejected and clear DownlinkMessage.
  CHECK(parseDownlink(id, getReplyTopic,
                      "{\"requestId\":123,\"properties\":{\"temp\":22.5}}", msg) == Error::InvalidMessage);
  CHECK(msg.requestId[0] == '\0' && msg.body[0] == '\0' && msg.bodyLen == 0);
  CHECK(parseDownlink(id, getReplyTopic,
                      "{\"requestId\":\"bad-id\",\"properties\":{\"temp\":22.5}}", msg) == Error::InvalidMessage);
  CHECK(msg.requestId[0] == '\0' && msg.body[0] == '\0' && msg.bodyLen == 0);
  CHECK(parseDownlink(id, getReplyTopic,
                      "{\"requestId\":null,\"properties\":{\"temp\":22.5}}", msg) == Error::InvalidMessage);
  CHECK(msg.requestId[0] == '\0' && msg.body[0] == '\0' && msg.bodyLen == 0);

  // Negative topics and JSON
  CHECK(parseDownlink(id, "tc/v1/other/dev_01/down/time/reply", timeBody, msg) == Error::UnsupportedTopic);
  CHECK(parseDownlink(id, "tc/v1/proj_1/dev_01/up/property/report", "{}", msg) == Error::UnsupportedTopic);
  CHECK(parseDownlink(id, "tc/v1/proj_1/dev_01/down/unknown", "{}", msg) == Error::UnsupportedTopic);
  CHECK(parseDownlink(id, getReplyTopic, "[1,2,3]", msg) == Error::InvalidJson);
  CHECK(parseDownlink(id, getReplyTopic, "{\"a\":1,\"\\u0061\":2}", msg) == Error::InvalidJson);
}

void testSecureZero() {
  unsigned char secret[32]{};
  for (std::size_t i = 0; i < sizeof(secret); ++i) {
    secret[i] = static_cast<unsigned char>(0xA5U ^ i);
  }
  secureZero(secret, sizeof(secret));
  for (std::size_t i = 0; i < sizeof(secret); ++i) {
    CHECK(secret[i] == 0U);
  }
  // Safe no-ops
  secureZero(nullptr, 16);
  unsigned char sentinel = 0x5AU;
  secureZero(&sentinel, 0);
  CHECK(sentinel == 0x5AU);
}

}  // namespace

int main() {
  testParseProjectKey();
  testIdentifiersAndValidators();
  testUuidAndHexFormatters();
  testRfc3339AndMacDerivation();
  testStrictJsonValidatorAndEscaper();
  testTopicAndClientIdBuilders();
  testUplinkEncoders();
  testDownlinkParser();
  testSecureZero();

  std::printf("[SUITE] test_protocol: passed=%d failed=%d\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
