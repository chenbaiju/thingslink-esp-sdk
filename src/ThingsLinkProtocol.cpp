#include "ThingsLinkProtocol.h"

#include <cstring>

namespace thingslink::esp {
namespace {

constexpr char kLowerHex[] = "0123456789abcdef";
constexpr char kUpperHex[] = "0123456789ABCDEF";
constexpr std::size_t kMaxErrorCodeBytes = 64;
constexpr std::size_t kMaxErrorMessageBytes = 500;
constexpr std::size_t kMaxLogComponentBytes = 32;
constexpr std::size_t kMaxLogMessageBytes = 500;
constexpr std::size_t kMaxPropertyGetKeysHardLimit = 1024;

inline bool isAsciiDigit(char c) noexcept {
  return c >= '0' && c <= '9';
}

inline bool isAsciiLower(char c) noexcept {
  return c >= 'a' && c <= 'z';
}

inline bool isAsciiUpper(char c) noexcept {
  return c >= 'A' && c <= 'Z';
}

inline bool isAsciiAlnum(char c) noexcept {
  return isAsciiUpper(c) || isAsciiLower(c) || isAsciiDigit(c);
}

inline bool isLowerHex(char c) noexcept {
  return isAsciiDigit(c) || (c >= 'a' && c <= 'f');
}

inline int hexDigitValue(char c) noexcept {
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

inline int decodeBase64UrlChar(char c) noexcept {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return 26 + (c - 'a');
  }
  if (c >= '0' && c <= '9') {
    return 52 + (c - '0');
  }
  if (c == '-') {
    return 62;
  }
  if (c == '_') {
    return 63;
  }
  return -1;
}

inline void clearBuffer(char* out, std::size_t outCap) noexcept {
  if (out != nullptr && outCap > 0) {
    out[0] = '\0';
  }
}

struct BufferWriter {
  char* data{nullptr};
  std::size_t cap{0};  // Maximum writable payload bytes excluding trailing NUL.
  std::size_t len{0};
  bool overflowed{false};

  BufferWriter(char* buf, std::size_t maxPayloadBytes) noexcept
      : data(buf), cap(maxPayloadBytes), len(0), overflowed(false) {}

  void put(char c) noexcept {
    if (overflowed || data == nullptr || len >= cap) {
      overflowed = true;
      return;
    }
    data[len++] = c;
  }

  void append(std::string_view sv) noexcept {
    if (sv.empty()) {
      return;
    }
    if (overflowed || data == nullptr || sv.size() > cap - len) {
      overflowed = true;
      return;
    }
    std::memcpy(data + len, sv.data(), sv.size());
    len += sv.size();
  }

  void appendUint64(std::uint64_t value) noexcept {
    char digits[21]{};
    std::size_t count = 0;
    do {
      digits[count++] = static_cast<char>('0' + (value % 10ULL));
      value /= 10ULL;
    } while (value > 0);
    while (count > 0) {
      put(digits[--count]);
    }
  }

  void appendJsonEscaped(std::string_view sv) noexcept {
    put('"');
    for (std::size_t i = 0; i < sv.size(); ++i) {
      const unsigned char c = static_cast<unsigned char>(sv[i]);
      switch (c) {
        case '"':
          append("\\\"");
          break;
        case '\\':
          append("\\\\");
          break;
        case '\b':
          append("\\b");
          break;
        case '\f':
          append("\\f");
          break;
        case '\n':
          append("\\n");
          break;
        case '\r':
          append("\\r");
          break;
        case '\t':
          append("\\t");
          break;
        default:
          if (c < 0x20U) {
            char esc[6] = {'\\', 'u', '0', '0',
                           kLowerHex[(c >> 4) & 0x0FU],
                           kLowerHex[c & 0x0FU]};
            append(std::string_view(esc, sizeof(esc)));
          } else {
            put(static_cast<char>(c));
          }
          break;
      }
    }
    put('"');
  }

  void finalize() noexcept {
    if (data != nullptr && !overflowed) {
      data[len] = '\0';
    }
  }
};

void formatUuidBytes(const std::uint8_t bytes[16], char (&out37)[37]) noexcept {
  std::size_t pos = 0;
  for (std::size_t i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out37[pos++] = '-';
    }
    out37[pos++] = kLowerHex[(bytes[i] >> 4) & 0x0FU];
    out37[pos++] = kLowerHex[bytes[i] & 0x0FU];
  }
  out37[36] = '\0';
}

bool isValidUuidWithVersion(std::string_view sv, char versionChar) noexcept {
  if (sv.size() != 36) {
    return false;
  }
  if (sv[14] != versionChar) {
    return false;
  }
  const char variant = sv[19];
  if (variant != '8' && variant != '9' && variant != 'a' && variant != 'b') {
    return false;
  }
  for (std::size_t i = 0; i < 36; ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (sv[i] != '-') {
        return false;
      }
    } else if (!isLowerHex(sv[i])) {
      return false;
    }
  }
  return true;
}

Error buildTopicWithSuffix(const RoutingIdentity& routing,
                           std::string_view suffix,
                           char* out,
                           std::size_t outCap) noexcept {
  clearBuffer(out, outCap);
  if (!isValidRoutingIdentity(routing)) {
    return Error::InvalidIdentity;
  }
  // Format: tc/v1/{projectCode}/{deviceKey}/{suffix}
  const std::size_t totalLen =
      6 + routing.projectCode.size() + 1 + routing.deviceKey.size() + 1 + suffix.size();
  if (totalLen > kMaxTopicBytes) {
    return Error::TooLarge;
  }
  if (out == nullptr || outCap < totalLen + 1) {
    return Error::BufferTooSmall;
  }
  BufferWriter w(out, outCap - 1);
  w.append("tc/v1/");
  w.append(routing.projectCode);
  w.put('/');
  w.append(routing.deviceKey);
  w.put('/');
  w.append(suffix);
  if (w.overflowed) {
    clearBuffer(out, outCap);
    return Error::BufferTooSmall;
  }
  w.finalize();
  return Error::Ok;
}

Error buildTwoPartTopic(const RoutingIdentity& routing,
                        std::string_view prefixSegment,
                        std::string_view param,
                        std::string_view tailSegment,
                        char* out,
                        std::size_t outCap) noexcept {
  clearBuffer(out, outCap);
  if (!isValidRoutingIdentity(routing)) {
    return Error::InvalidIdentity;
  }
  const std::size_t totalLen = 6 + routing.projectCode.size() + 1 + routing.deviceKey.size() + 1 +
                               prefixSegment.size() + param.size() + tailSegment.size();
  if (totalLen > kMaxTopicBytes) {
    return Error::TooLarge;
  }
  if (out == nullptr || outCap < totalLen + 1) {
    return Error::BufferTooSmall;
  }
  BufferWriter w(out, outCap - 1);
  w.append("tc/v1/");
  w.append(routing.projectCode);
  w.put('/');
  w.append(routing.deviceKey);
  w.put('/');
  w.append(prefixSegment);
  w.append(param);
  w.append(tailSegment);
  if (w.overflowed) {
    clearBuffer(out, outCap);
    return Error::BufferTooSmall;
  }
  w.finalize();
  return Error::Ok;
}

// --- Strict RFC 8259 JSON parser, validator, and compact writer ---

bool parseFourHex(std::string_view sv, std::size_t pos, std::uint32_t& out) noexcept {
  if (pos + 4 > sv.size()) {
    return false;
  }
  std::uint32_t val = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const int d = hexDigitValue(sv[pos + i]);
    if (d < 0) {
      return false;
    }
    val = (val << 4) | static_cast<std::uint32_t>(d);
  }
  out = val;
  return true;
}

// Decodes the next Unicode scalar value from validated raw JSON string content (without quotes).
// Returns false on invalid escape/UTF-8 or at end of string (check cursor == content.size()).
bool nextJsonCodepoint(std::string_view content, std::size_t& cursor, std::uint32_t& outCp) noexcept {
  if (cursor >= content.size()) {
    return false;
  }
  const unsigned char c = static_cast<unsigned char>(content[cursor]);
  if (c < 0x20U) {
    return false;
  }
  if (c == '\\') {
    ++cursor;
    if (cursor >= content.size()) {
      return false;
    }
    const char esc = content[cursor++];
    switch (esc) {
      case '"':
        outCp = '"';
        return true;
      case '\\':
        outCp = '\\';
        return true;
      case '/':
        outCp = '/';
        return true;
      case 'b':
        outCp = 0x08U;
        return true;
      case 'f':
        outCp = 0x0CU;
        return true;
      case 'n':
        outCp = 0x0AU;
        return true;
      case 'r':
        outCp = 0x0DU;
        return true;
      case 't':
        outCp = 0x09U;
        return true;
      case 'u': {
        std::uint32_t u1 = 0;
        if (!parseFourHex(content, cursor, u1)) {
          return false;
        }
        cursor += 4;
        if (u1 == 0U) {
          return false;  // Reject \u0000.
        }
        if (u1 >= 0xDC00U && u1 <= 0xDFFFU) {
          return false;  // Reject lone low surrogate.
        }
        if (u1 >= 0xD800U && u1 <= 0xDBFFU) {
          if (cursor + 6 > content.size() || content[cursor] != '\\' ||
              content[cursor + 1] != 'u') {
            return false;  // Reject lone high surrogate.
          }
          cursor += 2;
          std::uint32_t u2 = 0;
          if (!parseFourHex(content, cursor, u2) || u2 < 0xDC00U || u2 > 0xDFFFU) {
            return false;
          }
          cursor += 4;
          outCp = 0x10000U + ((u1 - 0xD800U) << 10) + (u2 - 0xDC00U);
          return true;
        }
        outCp = u1;
        return true;
      }
      default:
        return false;
    }
  }
  if (c < 0x80U) {
    ++cursor;
    outCp = c;
    return true;
  }
  std::size_t extra = 0;
  std::uint32_t cp = 0;
  std::uint32_t minCp = 0;
  if (c >= 0xC2U && c <= 0xDFU) {
    extra = 1;
    cp = c & 0x1FU;
    minCp = 0x80U;
  } else if (c >= 0xE0U && c <= 0xEFU) {
    extra = 2;
    cp = c & 0x0FU;
    minCp = 0x800U;
  } else if (c >= 0xF0U && c <= 0xF4U) {
    extra = 3;
    cp = c & 0x07U;
    minCp = 0x10000U;
  } else {
    return false;
  }
  if (cursor + 1 + extra > content.size()) {
    return false;
  }
  ++cursor;
  for (std::size_t i = 0; i < extra; ++i) {
    const unsigned char d = static_cast<unsigned char>(content[cursor++]);
    if ((d & 0xC0U) != 0x80U) {
      return false;
    }
    cp = (cp << 6) | (d & 0x3FU);
  }
  if (cp < minCp || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
    return false;
  }
  outCp = cp;
  return true;
}

bool encodeUtf8Codepoint(std::uint32_t cp, char* out, std::size_t outCap, std::size_t& outPos) noexcept {
  if (cp <= 0x7FU) {
    if (outPos + 1 > outCap) {
      return false;
    }
    out[outPos++] = static_cast<char>(cp);
    return true;
  }
  if (cp <= 0x7FFU) {
    if (outPos + 2 > outCap) {
      return false;
    }
    out[outPos++] = static_cast<char>(0xC0U | (cp >> 6));
    out[outPos++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  if (cp <= 0xFFFFU) {
    if (outPos + 3 > outCap) {
      return false;
    }
    out[outPos++] = static_cast<char>(0xE0U | (cp >> 12));
    out[outPos++] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
    out[outPos++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  if (cp <= 0x10FFFFU) {
    if (outPos + 4 > outCap) {
      return false;
    }
    out[outPos++] = static_cast<char>(0xF0U | (cp >> 18));
    out[outPos++] = static_cast<char>(0x80U | ((cp >> 12) & 0x3FU));
    out[outPos++] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
    out[outPos++] = static_cast<char>(0x80U | (cp & 0x3FU));
    return true;
  }
  return false;
}

bool decodeJsonStringContent(std::string_view rawContent,
                             char* out,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept {
  outLen = 0;
  std::size_t cursor = 0;
  while (cursor < rawContent.size()) {
    std::uint32_t cp = 0;
    if (!nextJsonCodepoint(rawContent, cursor, cp)) {
      return false;
    }
    if (!encodeUtf8Codepoint(cp, out, outCap, outLen)) {
      return false;
    }
  }
  return true;
}

bool jsonStringContentsEqual(std::string_view a, bool aHasEscape,
                             std::string_view b, bool bHasEscape) noexcept {
  if (!aHasEscape && !bHasEscape) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
  }
  std::size_t ca = 0;
  std::size_t cb = 0;
  while (ca < a.size() && cb < b.size()) {
    std::uint32_t cpa = 0;
    std::uint32_t cpb = 0;
    if (!nextJsonCodepoint(a, ca, cpa) || !nextJsonCodepoint(b, cb, cpb)) {
      return false;
    }
    if (cpa != cpb) {
      return false;
    }
  }
  return ca == a.size() && cb == b.size();
}

bool jsonStringEqualsAscii(std::string_view rawContent, bool hasEscape, std::string_view target) noexcept {
  if (!hasEscape) {
    return rawContent == target;
  }
  std::size_t cursor = 0;
  std::size_t targetIdx = 0;
  while (cursor < rawContent.size() && targetIdx < target.size()) {
    std::uint32_t cp = 0;
    if (!nextJsonCodepoint(rawContent, cursor, cp)) {
      return false;
    }
    if (cp != static_cast<unsigned char>(target[targetIdx++])) {
      return false;
    }
  }
  return cursor == rawContent.size() && targetIdx == target.size();
}

bool jsonStringIsValidPropertyKey(std::string_view rawContent, bool hasEscape) noexcept {
  if (!hasEscape) {
    return isValidPropertyKey(rawContent);
  }
  char decoded[65]{};
  std::size_t decodedLen = 0;
  if (!decodeJsonStringContent(rawContent, decoded, 64, decodedLen)) {
    return false;
  }
  return isValidPropertyKey(std::string_view(decoded, decodedLen));
}

enum class JsonValueType : std::uint8_t {
  Null = 0,
  Bool,
  Number,
  String,
  Array,
  Object
};

struct NumberValue {
  bool negative{false};
  bool isInteger{false};
  std::uint64_t absIntValue{0};
};

struct JsonParseOptions {
  std::size_t maxDepth{kMaxJsonDepth};
  std::size_t maxNodes{kMaxJsonNodes};  // 0 means no global 256-node cap (used by eventParamsMode).
  bool requireRootObject{false};
  bool requireTopLevelPropertyKeys{false};
  std::size_t minTopLevelKeys{0};
  std::size_t maxTopLevelKeys{0};  // 0 means unbounded beyond maxNodes/maxBytes.
  bool eventParamsMode{false};     // Enforces depth<=8 inside params, no null, nested caps, all keys valid.
};

struct DownlinkFields {
  bool capture{false};
  bool checkPropertiesObject{false};

  std::uint16_t topLevelCount{0};

  bool hasRequestId{false};
  bool requestIdIsString{false};
  std::uint16_t requestIdStart{0};
  std::uint16_t requestIdLen{0};
  bool requestIdHasEscape{false};

  bool hasServerTimeMs{false};
  bool serverTimeMsIsNumber{false};
  NumberValue serverTimeMs{};

  bool hasResolutionMs{false};
  bool resolutionMsIsNumber{false};
  NumberValue resolutionMs{};

  bool hasTargetDeviceKey{false};
  bool targetDeviceKeyIsString{false};
  std::uint16_t targetDeviceKeyStart{0};
  std::uint16_t targetDeviceKeyLen{0};
  bool targetDeviceKeyHasEscape{false};

  bool hasCommandKey{false};
  bool commandKeyIsString{false};
  std::uint16_t commandKeyStart{0};
  std::uint16_t commandKeyLen{0};
  bool commandKeyHasEscape{false};

  bool hasAttempt{false};
  bool attemptIsNumber{false};
  NumberValue attempt{};

  bool hasInput{false};
  bool inputIsObject{false};
  std::uint16_t inputStart{0};
  std::uint16_t inputEnd{0};

  bool hasProperties{false};
  bool propertiesIsValidObject{false};
  std::uint16_t propertiesStart{0};
  std::uint16_t propertiesEnd{0};
};

inline bool isJsonWs(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

inline void skipJsonWs(std::string_view input, std::size_t& pos) noexcept {
  while (pos < input.size() && isJsonWs(input[pos])) {
    ++pos;
  }
}

bool scanValidatedJsonString(std::string_view input,
                             std::size_t& pos,
                             std::size_t& outContentStart,
                             std::size_t& outContentLen,
                             bool& outHasEscape) noexcept {
  if (pos >= input.size() || input[pos] != '"') {
    return false;
  }
  ++pos;
  outContentStart = pos;
  outHasEscape = false;
  while (pos < input.size()) {
    const char c = input[pos++];
    if (c == '\\') {
      outHasEscape = true;
      if (pos >= input.size()) {
        return false;
      }
      ++pos;
    } else if (c == '"') {
      outContentLen = (pos - 1) - outContentStart;
      return true;
    }
  }
  return false;
}

// Non-recursive, zero-stack-array skipper over a previously validated RFC 8259 JSON value.
bool skipValidatedJsonValue(std::string_view input, std::size_t& pos) noexcept {
  if (pos >= input.size()) {
    return false;
  }
  const char first = input[pos];
  if (first == '"') {
    std::size_t unusedStart = 0;
    std::size_t unusedLen = 0;
    bool unusedEsc = false;
    return scanValidatedJsonString(input, pos, unusedStart, unusedLen, unusedEsc);
  }
  if (first == '{' || first == '[') {
    std::size_t depth = 0;
    bool inString = false;
    while (pos < input.size()) {
      const char c = input[pos++];
      if (inString) {
        if (c == '\\') {
          if (pos >= input.size()) {
            return false;
          }
          ++pos;
        } else if (c == '"') {
          inString = false;
        }
      } else {
        if (c == '"') {
          inString = true;
        } else if (c == '{' || c == '[') {
          ++depth;
        } else if (c == '}' || c == ']') {
          if (depth == 0) {
            return false;
          }
          --depth;
          if (depth == 0) {
            return true;
          }
        }
      }
    }
    return false;
  }
  // Validated number, true, false, or null token.
  while (pos < input.size()) {
    const char c = input[pos];
    if (isJsonWs(c) || c == ',' || c == '}' || c == ']') {
      return true;
    }
    ++pos;
  }
  return true;
}

// Re-scans already-validated sibling keys in the current object from objContentStart up to
// currentKeyQuoteStart with zero recursion and zero stack buffers.
bool hasDuplicateSiblingKey(std::string_view input,
                            std::size_t objContentStart,
                            std::size_t currentKeyQuoteStart,
                            std::string_view currentRawKey,
                            bool currentHasEscape) noexcept {
  std::size_t p = objContentStart;
  while (p < currentKeyQuoteStart) {
    skipJsonWs(input, p);
    if (p >= currentKeyQuoteStart) {
      return false;
    }
    std::size_t prevStart = 0;
    std::size_t prevLen = 0;
    bool prevHasEscape = false;
    if (!scanValidatedJsonString(input, p, prevStart, prevLen, prevHasEscape)) {
      return true;  // Fail closed on unexpected state.
    }
    if (jsonStringContentsEqual(input.substr(prevStart, prevLen), prevHasEscape,
                                currentRawKey, currentHasEscape)) {
      return true;
    }
    skipJsonWs(input, p);
    if (p >= currentKeyQuoteStart || input[p] != ':') {
      return true;
    }
    ++p;
    skipJsonWs(input, p);
    if (!skipValidatedJsonValue(input, p)) {
      return true;
    }
    skipJsonWs(input, p);
    if (p >= currentKeyQuoteStart) {
      return false;
    }
    if (input[p] != ',') {
      return true;
    }
    ++p;
  }
  return false;
}

class StrictJsonParser {
 public:
  StrictJsonParser(std::string_view input,
                   const JsonParseOptions& opts,
                   BufferWriter* compactOut,
                   DownlinkFields* downlinkFields) noexcept
      : input_(input),
        opts_(opts),
        compactOut_(compactOut),
        downlink_(downlinkFields) {}

  bool parse() noexcept {
    if (input_.empty() || input_.size() > kMaxJsonBytes || !isValidUtf8(input_)) {
      return false;
    }
    skipWs();
    JsonValueType rootType = JsonValueType::Null;
    NumberValue unusedNum{};
    std::uint16_t unusedStart = 0;
    std::uint16_t unusedLen = 0;
    bool unusedEsc = false;
    if (!parseValue(0, false, compactOut_, rootType, unusedNum, unusedStart, unusedLen, unusedEsc)) {
      return false;
    }
    if (opts_.requireRootObject && rootType != JsonValueType::Object) {
      return false;
    }
    skipWs();
    return pos_ == input_.size();
  }

 private:
  static bool isWs(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
  }

  void skipWs() noexcept {
    while (pos_ < input_.size() && isWs(input_[pos_])) {
      ++pos_;
    }
  }

  bool parseStringToken(std::uint16_t& outStart,
                        std::uint16_t& outLen,
                        bool& outHasEscape,
                        BufferWriter* writer,
                        bool normalizeEscapedKey) noexcept {
    if (pos_ >= input_.size() || input_[pos_] != '"') {
      return false;
    }
    const std::size_t quoteStart = pos_;
    ++pos_;
    const std::size_t contentStart = pos_;
    bool hasEscape = false;
    while (pos_ < input_.size()) {
      const unsigned char c = static_cast<unsigned char>(input_[pos_]);
      if (c == '"') {
        const std::size_t contentLen = pos_ - contentStart;
        const std::string_view rawContent = input_.substr(contentStart, contentLen);
        if (hasEscape) {
          // Validate all escapes, reject \u0000 and lone surrogates.
          std::size_t cursor = 0;
          while (cursor < rawContent.size()) {
            std::uint32_t cp = 0;
            if (!nextJsonCodepoint(rawContent, cursor, cp)) {
              return false;
            }
          }
        }
        ++pos_;
        outStart = static_cast<std::uint16_t>(contentStart);
        outLen = static_cast<std::uint16_t>(contentLen);
        outHasEscape = hasEscape;
        if (writer != nullptr) {
          if (normalizeEscapedKey && hasEscape) {
            char decoded[65]{};
            std::size_t decodedLen = 0;
            if (!decodeJsonStringContent(rawContent, decoded, 64, decodedLen)) {
              return false;
            }
            writer->appendJsonEscaped(std::string_view(decoded, decodedLen));
          } else {
            writer->append(input_.substr(quoteStart, pos_ - quoteStart));
          }
        }
        return true;
      }
      if (c < 0x20U) {
        return false;
      }
      if (c == '\\') {
        hasEscape = true;
        ++pos_;
        if (pos_ >= input_.size()) {
          return false;
        }
        ++pos_;
      } else {
        ++pos_;
      }
    }
    return false;
  }

  bool parseNumberToken(NumberValue& outNum, BufferWriter* writer) noexcept {
    const std::size_t tokenStart = pos_;
    outNum = NumberValue{};
    bool negative = false;
    if (pos_ < input_.size() && input_[pos_] == '-') {
      negative = true;
      ++pos_;
    }
    if (pos_ >= input_.size()) {
      return false;
    }
    const std::size_t intStart = pos_;
    if (input_[pos_] == '0') {
      ++pos_;
      if (pos_ < input_.size() && isAsciiDigit(input_[pos_])) {
        return false;  // Leading zero forbidden.
      }
    } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
      while (pos_ < input_.size() && isAsciiDigit(input_[pos_])) {
        ++pos_;
      }
    } else {
      return false;
    }
    const std::size_t intEnd = pos_;

    std::size_t fracStart = pos_;
    std::size_t fracEnd = pos_;
    if (pos_ < input_.size() && input_[pos_] == '.') {
      ++pos_;
      fracStart = pos_;
      if (pos_ >= input_.size() || !isAsciiDigit(input_[pos_])) {
        return false;
      }
      while (pos_ < input_.size() && isAsciiDigit(input_[pos_])) {
        ++pos_;
      }
      fracEnd = pos_;
    }

    std::int64_t expVal = 0;
    if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
      ++pos_;
      bool expNeg = false;
      if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
        expNeg = (input_[pos_] == '-');
        ++pos_;
      }
      if (pos_ >= input_.size() || !isAsciiDigit(input_[pos_])) {
        return false;
      }
      std::int64_t expMag = 0;
      while (pos_ < input_.size() && isAsciiDigit(input_[pos_])) {
        const int digit = input_[pos_] - '0';
        if (expMag < 1000000000LL) {
          expMag = expMag * 10LL + digit;
        }
        ++pos_;
      }
      expVal = expNeg ? -expMag : expMag;
    }

    const std::size_t intLen = intEnd - intStart;
    const std::size_t fracLen = fracEnd - fracStart;
    const std::size_t totalDigits = intLen + fracLen;

    auto digitAt = [&](std::size_t idx) noexcept -> char {
      return idx < intLen ? input_[intStart + idx] : input_[fracStart + (idx - intLen)];
    };

    bool foundNonZero = false;
    std::size_t firstNonZeroIdx = 0;
    for (std::size_t i = 0; i < totalDigits; ++i) {
      if (digitAt(i) != '0') {
        foundNonZero = true;
        firstNonZeroIdx = i;
        break;
      }
    }

    if (!foundNonZero) {
      outNum.negative = false;
      outNum.isInteger = true;
      outNum.absIntValue = 0;
    } else {
      const std::int64_t intDigits =
          static_cast<std::int64_t>(intLen) - static_cast<std::int64_t>(firstNonZeroIdx) + expVal;
      if (intDigits > 16) {
        return false;  // >= 10^16 > 2^53 - 1 (or non-finite overflow).
      }
      if (intDigits <= 0) {
        outNum.negative = negative;
        outNum.isInteger = false;
        outNum.absIntValue = 0;
      } else {
        std::uint64_t intPart = 0;
        const std::size_t intDigitCount = static_cast<std::size_t>(intDigits);
        for (std::size_t k = 0; k < intDigitCount; ++k) {
          const std::size_t idx = firstNonZeroIdx + k;
          const std::uint64_t d =
              idx < totalDigits ? static_cast<std::uint64_t>(digitAt(idx) - '0') : 0ULL;
          intPart = intPart * 10ULL + d;
        }
        bool hasNonZeroFrac = false;
        for (std::size_t idx = firstNonZeroIdx + intDigitCount; idx < totalDigits; ++idx) {
          if (digitAt(idx) != '0') {
            hasNonZeroFrac = true;
            break;
          }
        }
        if (intPart > kMaxSafeJsonInteger ||
            (intPart == kMaxSafeJsonInteger && hasNonZeroFrac)) {
          return false;
        }
        outNum.negative = negative;
        outNum.isInteger = !hasNonZeroFrac;
        outNum.absIntValue = intPart;
      }
    }

    if (writer != nullptr) {
      writer->append(input_.substr(tokenStart, pos_ - tokenStart));
    }
    return true;
  }

  bool parseObject(std::size_t eventDepth,
                   bool validatePropertyMembers,
                   BufferWriter* writer,
                   std::size_t* outMemberCount,
                   bool* outAllKeysValid) noexcept {
    if (pos_ >= input_.size() || input_[pos_] != '{') {
      return false;
    }
    if (++containerDepth_ > opts_.maxDepth) {
      return false;
    }
    ++pos_;
    if (writer != nullptr) {
      writer->put('{');
    }
    const std::size_t objContentStart = pos_;
    skipWs();

    std::size_t memberCount = 0;
    bool allKeysValid = true;
    const bool isRoot = (containerDepth_ == 1);

    if (pos_ < input_.size() && input_[pos_] == '}') {
      ++pos_;
      if (writer != nullptr) {
        writer->put('}');
      }
      --containerDepth_;
      if (isRoot && opts_.minTopLevelKeys > 0) {
        return false;
      }
      if (outMemberCount != nullptr) {
        *outMemberCount = 0;
      }
      if (outAllKeysValid != nullptr) {
        *outAllKeysValid = true;
      }
      return true;
    }

    for (;;) {
      skipWs();
      const std::size_t keyQuoteStart = pos_;
      std::uint16_t keyStart = 0;
      std::uint16_t keyLen = 0;
      bool keyHasEscape = false;
      const bool shouldNormalizeKey =
          (isRoot && opts_.requireTopLevelPropertyKeys) || opts_.eventParamsMode ||
          validatePropertyMembers;

      if (memberCount > 0 && writer != nullptr) {
        writer->put(',');
      }
      if (!parseStringToken(keyStart, keyLen, keyHasEscape, writer, shouldNormalizeKey)) {
        return false;
      }

      const std::string_view rawKey = input_.substr(keyStart, keyLen);
      if (memberCount > 0 &&
          hasDuplicateSiblingKey(input_, objContentStart, keyQuoteStart, rawKey, keyHasEscape)) {
        return false;  // Duplicate key after JSON unescaping.
      }

      ++memberCount;
      if (isRoot) {
        if (opts_.maxTopLevelKeys > 0 && memberCount > opts_.maxTopLevelKeys) {
          return false;
        }
        if (opts_.requireTopLevelPropertyKeys &&
            !jsonStringIsValidPropertyKey(rawKey, keyHasEscape)) {
          return false;
        }
      }
      if (opts_.eventParamsMode) {
        if (eventDepth == 0) {
          if (memberCount > kMaxEventParamKeys) {
            return false;
          }
        } else {
          if (memberCount > kMaxNestedObjectMembers) {
            return false;
          }
        }
        if (!jsonStringIsValidPropertyKey(rawKey, keyHasEscape)) {
          return false;
        }
      }
      if (validatePropertyMembers) {
        if (memberCount > kMaxPropertyKeys ||
            !jsonStringIsValidPropertyKey(rawKey, keyHasEscape)) {
          allKeysValid = false;
        }
      }

      skipWs();
      if (pos_ >= input_.size() || input_[pos_] != ':') {
        return false;
      }
      ++pos_;
      if (writer != nullptr) {
        writer->put(':');
      }
      skipWs();

      const bool captureDownlinkMember = (isRoot && downlink_ != nullptr && downlink_->capture);
      const bool isPropertiesMember =
          captureDownlinkMember && downlink_->checkPropertiesObject &&
          jsonStringEqualsAscii(rawKey, keyHasEscape, "properties");

      const std::size_t valStart = pos_;
      JsonValueType valType = JsonValueType::Null;
      NumberValue valNum{};
      std::uint16_t valStrStart = 0;
      std::uint16_t valStrLen = 0;
      bool valStrEsc = false;

      std::size_t propMemberCount = 0;
      bool propAllKeysValid = false;
      const std::size_t childEventDepth = opts_.eventParamsMode ? (eventDepth + 1) : 0;

      if (isPropertiesMember && pos_ < input_.size() && input_[pos_] == '{') {
        if (opts_.maxNodes > 0 && ++nodeCount_ > opts_.maxNodes) {
          return false;
        }
        valType = JsonValueType::Object;
        if (!parseObject(childEventDepth, true, writer, &propMemberCount, &propAllKeysValid)) {
          return false;
        }
      } else {
        if (!parseValue(childEventDepth, false, writer, valType, valNum,
                        valStrStart, valStrLen, valStrEsc)) {
          return false;
        }
      }
      const std::size_t valEnd = pos_;

      if (captureDownlinkMember) {
        downlink_->topLevelCount = static_cast<std::uint16_t>(memberCount);
        if (jsonStringEqualsAscii(rawKey, keyHasEscape, "requestId")) {
          downlink_->hasRequestId = true;
          downlink_->requestIdIsString = (valType == JsonValueType::String);
          downlink_->requestIdStart = valStrStart;
          downlink_->requestIdLen = valStrLen;
          downlink_->requestIdHasEscape = valStrEsc;
        } else if (jsonStringEqualsAscii(rawKey, keyHasEscape, "serverTimeMs")) {
          downlink_->hasServerTimeMs = true;
          downlink_->serverTimeMsIsNumber = (valType == JsonValueType::Number);
          downlink_->serverTimeMs = valNum;
        } else if (jsonStringEqualsAscii(rawKey, keyHasEscape, "resolutionMs")) {
          downlink_->hasResolutionMs = true;
          downlink_->resolutionMsIsNumber = (valType == JsonValueType::Number);
          downlink_->resolutionMs = valNum;
        } else if (jsonStringEqualsAscii(rawKey, keyHasEscape, "targetDeviceKey")) {
          downlink_->hasTargetDeviceKey = true;
          downlink_->targetDeviceKeyIsString = (valType == JsonValueType::String);
          downlink_->targetDeviceKeyStart = valStrStart;
          downlink_->targetDeviceKeyLen = valStrLen;
          downlink_->targetDeviceKeyHasEscape = valStrEsc;
        } else if (jsonStringEqualsAscii(rawKey, keyHasEscape, "commandKey")) {
          downlink_->hasCommandKey = true;
          downlink_->commandKeyIsString = (valType == JsonValueType::String);
          downlink_->commandKeyStart = valStrStart;
          downlink_->commandKeyLen = valStrLen;
          downlink_->commandKeyHasEscape = valStrEsc;
        } else if (jsonStringEqualsAscii(rawKey, keyHasEscape, "attempt")) {
          downlink_->hasAttempt = true;
          downlink_->attemptIsNumber = (valType == JsonValueType::Number);
          downlink_->attempt = valNum;
        } else if (jsonStringEqualsAscii(rawKey, keyHasEscape, "input")) {
          downlink_->hasInput = true;
          downlink_->inputIsObject = (valType == JsonValueType::Object);
          downlink_->inputStart = static_cast<std::uint16_t>(valStart);
          downlink_->inputEnd = static_cast<std::uint16_t>(valEnd);
        } else if (jsonStringEqualsAscii(rawKey, keyHasEscape, "properties")) {
          downlink_->hasProperties = true;
          downlink_->propertiesIsValidObject =
              (valType == JsonValueType::Object) &&
              (isPropertiesMember && propMemberCount >= 1 && propMemberCount <= kMaxPropertyKeys &&
               propAllKeysValid);
          downlink_->propertiesStart = static_cast<std::uint16_t>(valStart);
          downlink_->propertiesEnd = static_cast<std::uint16_t>(valEnd);
        }
      }

      skipWs();
      if (pos_ >= input_.size()) {
        return false;
      }
      if (input_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (input_[pos_] == '}') {
        ++pos_;
        if (writer != nullptr) {
          writer->put('}');
        }
        --containerDepth_;
        if (isRoot && memberCount < opts_.minTopLevelKeys) {
          return false;
        }
        if (outMemberCount != nullptr) {
          *outMemberCount = memberCount;
        }
        if (outAllKeysValid != nullptr) {
          *outAllKeysValid = allKeysValid;
        }
        return true;
      }
      return false;
    }
  }

  bool parseArray(std::size_t eventDepth, BufferWriter* writer) noexcept {
    if (pos_ >= input_.size() || input_[pos_] != '[') {
      return false;
    }
    if (++containerDepth_ > opts_.maxDepth) {
      return false;
    }
    ++pos_;
    if (writer != nullptr) {
      writer->put('[');
    }
    skipWs();

    if (pos_ < input_.size() && input_[pos_] == ']') {
      ++pos_;
      if (writer != nullptr) {
        writer->put(']');
      }
      --containerDepth_;
      return true;
    }

    std::size_t itemCount = 0;
    for (;;) {
      skipWs();
      ++itemCount;
      if (opts_.eventParamsMode && itemCount > kMaxNestedArrayItems) {
        return false;
      }
      if (itemCount > 1 && writer != nullptr) {
        writer->put(',');
      }
      JsonValueType itemType = JsonValueType::Null;
      NumberValue unusedNum{};
      std::uint16_t unusedStart = 0;
      std::uint16_t unusedLen = 0;
      bool unusedEsc = false;
      const std::size_t childEventDepth = opts_.eventParamsMode ? (eventDepth + 1) : 0;
      if (!parseValue(childEventDepth, false, writer, itemType, unusedNum,
                      unusedStart, unusedLen, unusedEsc)) {
        return false;
      }
      skipWs();
      if (pos_ >= input_.size()) {
        return false;
      }
      if (input_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (input_[pos_] == ']') {
        ++pos_;
        if (writer != nullptr) {
          writer->put(']');
        }
        --containerDepth_;
        return true;
      }
      return false;
    }
  }

  bool parseValue(std::size_t eventDepth,
                  bool validatePropertyMembers,
                  BufferWriter* writer,
                  JsonValueType& outType,
                  NumberValue& outNum,
                  std::uint16_t& outStrStart,
                  std::uint16_t& outStrLen,
                  bool& outStrHasEscape) noexcept {
    if (opts_.eventParamsMode && eventDepth > kMaxEventParamDepth) {
      return false;
    }
    if (opts_.maxNodes > 0 && ++nodeCount_ > opts_.maxNodes) {
      return false;
    }
    if (pos_ >= input_.size()) {
      return false;
    }
    const char c = input_[pos_];
    if (c == '{') {
      outType = JsonValueType::Object;
      return parseObject(eventDepth, validatePropertyMembers, writer, nullptr, nullptr);
    }
    if (c == '[') {
      outType = JsonValueType::Array;
      return parseArray(eventDepth, writer);
    }
    if (c == '"') {
      outType = JsonValueType::String;
      return parseStringToken(outStrStart, outStrLen, outStrHasEscape, writer, false);
    }
    if (c == 't') {
      if (pos_ + 4 > input_.size() || input_.substr(pos_, 4) != "true") {
        return false;
      }
      pos_ += 4;
      outType = JsonValueType::Bool;
      if (writer != nullptr) {
        writer->append("true");
      }
      return true;
    }
    if (c == 'f') {
      if (pos_ + 5 > input_.size() || input_.substr(pos_, 5) != "false") {
        return false;
      }
      pos_ += 5;
      outType = JsonValueType::Bool;
      if (writer != nullptr) {
        writer->append("false");
      }
      return true;
    }
    if (c == 'n') {
      if (pos_ + 4 > input_.size() || input_.substr(pos_, 4) != "null") {
        return false;
      }
      if (opts_.eventParamsMode) {
        return false;  // Explicit null forbidden at every level in event params.
      }
      pos_ += 4;
      outType = JsonValueType::Null;
      if (writer != nullptr) {
        writer->append("null");
      }
      return true;
    }
    if (c == '-' || isAsciiDigit(c)) {
      outType = JsonValueType::Number;
      return parseNumberToken(outNum, writer);
    }
    return false;
  }

  std::string_view input_;
  const JsonParseOptions& opts_;
  BufferWriter* compactOut_;
  DownlinkFields* downlink_;
  std::size_t pos_{0};
  std::size_t containerDepth_{0};
  std::size_t nodeCount_{0};
};

static_assert(sizeof(StrictJsonParser) < 100, "StrictJsonParser must remain compact for embedded stacks");

bool matchDownlinkTopicPrefix(const RoutingIdentity& routing,
                              std::string_view topic,
                              std::string_view& outSuffix) noexcept {
  const std::size_t projLen = routing.projectCode.size();
  const std::size_t devLen = routing.deviceKey.size();
  const std::size_t prefixLen = 6 + projLen + 1 + devLen + 6;
  if (prefixLen > kMaxTopicBytes || topic.size() < prefixLen) {
    return false;
  }
  if (topic.substr(0, 6) != "tc/v1/" ||
      topic.substr(6, projLen) != routing.projectCode ||
      topic[6 + projLen] != '/' ||
      topic.substr(7 + projLen, devLen) != routing.deviceKey ||
      topic.substr(7 + projLen + devLen, 6) != "/down/") {
    return false;
  }
  outSuffix = topic.substr(prefixLen);
  return true;
}

bool compactDownlinkObjectSlice(std::string_view slice,
                                bool requirePropertyKeys,
                                char* outBuf,
                                std::size_t& outLen) noexcept {
  BufferWriter w(outBuf, kMaxJsonBytes);
  JsonParseOptions bodyOpts{};
  bodyOpts.requireRootObject = true;
  if (requirePropertyKeys) {
    bodyOpts.requireTopLevelPropertyKeys = true;
    bodyOpts.minTopLevelKeys = 1;
    bodyOpts.maxTopLevelKeys = kMaxPropertyKeys;
  }
  StrictJsonParser bodyParser(slice, bodyOpts, &w, nullptr);
  if (!bodyParser.parse() || w.overflowed) {
    outLen = 0;
    return false;
  }
  w.finalize();
  outLen = w.len;
  return true;
}

const char* replyStatusName(ReplyStatus status) noexcept {
  switch (status) {
    case ReplyStatus::Ack:
      return "ACK";
    case ReplyStatus::Success:
      return "SUCCESS";
    case ReplyStatus::Failed:
      return "FAILED";
  }
  return nullptr;
}

const char* logLevelName(LogLevel level) noexcept {
  switch (level) {
    case LogLevel::Debug:
      return "DEBUG";
    case LogLevel::Info:
      return "INFO";
    case LogLevel::Warn:
      return "WARN";
    case LogLevel::Error:
      return "ERROR";
  }
  return nullptr;
}

bool isValidLogComponent(std::string_view component) noexcept {
  if (component.empty() || component.size() > kMaxLogComponentBytes ||
      !isAsciiAlnum(component.front())) {
    return false;
  }
  for (char c : component) {
    if (!isAsciiAlnum(c) && c != '_' && c != '.' && c != '-') {
      return false;
    }
  }
  return true;
}

Error encodeReplyCommon(const RoutingIdentity& routing,
                        bool isPropertySet,
                        std::string_view correlationId,
                        std::string_view messageId,
                        std::uint64_t utcMs,
                        bool clockTrusted,
                        ReplyStatus status,
                        std::string_view outputJson,
                        std::string_view errorCode,
                        std::string_view errorMessage,
                        OutboundMessage& out) noexcept {
  out.clear();
  auto fail = [&](Error err) noexcept -> Error {
    out.clear();
    return err;
  };

  Error err = isPropertySet
                  ? buildPropertySetReplyTopic(routing, out.topic, sizeof(out.topic))
                  : buildCommandReplyTopic(routing, correlationId, out.topic, sizeof(out.topic));
  if (err != Error::Ok) {
    return fail(err);
  }
  if (isPropertySet && !isValidUuidV7(correlationId)) {
    return fail(Error::InvalidId);
  }
  if (!isValidUuidV7(messageId)) {
    return fail(Error::InvalidId);
  }
  char occurredAt[32]{};
  err = formatRfc3339Utc(utcMs, clockTrusted, occurredAt);
  if (err != Error::Ok) {
    return fail(err);
  }
  const char* statusText = replyStatusName(status);
  if (statusText == nullptr) {
    return fail(Error::InvalidMessage);
  }
  if (status != ReplyStatus::Failed && (!errorCode.empty() || !errorMessage.empty())) {
    return fail(Error::InvalidMessage);
  }
  if (errorCode.size() > kMaxErrorCodeBytes || errorMessage.size() > kMaxErrorMessageBytes ||
      !isValidUtf8(errorCode) || !isValidUtf8(errorMessage)) {
    return fail(Error::InvalidMessage);
  }
  if (outputJson.size() > kMaxJsonBytes) {
    return fail(Error::TooLarge);
  }

  BufferWriter w(out.payload, kMaxJsonBytes);
  w.append("{\"messageId\":\"");
  w.append(messageId);
  if (isPropertySet) {
    w.append("\",\"requestId\":\"");
    w.append(correlationId);
  }
  w.append("\",\"occurredAt\":\"");
  w.append(occurredAt);
  w.append("\",\"status\":\"");
  w.append(statusText);
  w.put('"');
  if (!errorCode.empty()) {
    w.append(",\"errorCode\":");
    w.appendJsonEscaped(errorCode);
  }
  if (!errorMessage.empty()) {
    w.append(",\"message\":");
    w.appendJsonEscaped(errorMessage);
  }
  w.append(",\"output\":");

  JsonParseOptions opts{};
  opts.requireRootObject = true;
  StrictJsonParser parser(outputJson, opts, &w, nullptr);
  if (!parser.parse()) {
    return fail(Error::InvalidJson);
  }

  w.put('}');
  if (w.overflowed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  out.payloadLen = w.len;
  out.qos = 1;
  out.retained = false;
  return Error::Ok;
}

}  // namespace

// --- Public API implementation ---

bool isValidIdentifier(std::string_view sv) noexcept {
  if (sv.empty() || sv.size() > 64 || !isAsciiAlnum(sv.front())) {
    return false;
  }
  for (char c : sv) {
    if (!isAsciiAlnum(c) && c != '_' && c != '-') {
      return false;
    }
  }
  return true;
}

bool isValidRoutingIdentity(const RoutingIdentity& routing) noexcept {
  return isValidIdentifier(routing.projectCode) && isValidIdentifier(routing.deviceKey);
}

bool isValidPropertyKey(std::string_view sv) noexcept {
  if (sv.empty() || sv.size() > 64) {
    return false;
  }
  for (char c : sv) {
    if (!isAsciiAlnum(c) && c != '_' && c != '-') {
      return false;
    }
  }
  return true;
}

bool isValidProductIdentifier(std::string_view sv) noexcept {
  if (sv.size() < 3 || sv.size() > 128) {
    return false;
  }
  std::size_t segments = 0;
  std::size_t segStart = 0;
  for (std::size_t i = 0; i <= sv.size(); ++i) {
    if (i == sv.size() || sv[i] == '.') {
      const std::size_t segLen = i - segStart;
      if (segLen == 0) {
        return false;
      }
      ++segments;
      segStart = i + 1;
    } else {
      const char c = sv[i];
      if (!isAsciiLower(c) && !isAsciiDigit(c) && c != '-') {
        return false;
      }
    }
  }
  return segments >= 2;
}

bool isValidDataStreamSuffix(std::string_view sv) noexcept {
  if (sv.empty() || 5 + sv.size() > kMaxTopicBytes) {
    return false;
  }
  if (sv.front() == '/' || sv.back() == '/') {
    return false;
  }
  std::size_t segments = 0;
  std::size_t segStart = 0;
  for (std::size_t i = 0; i <= sv.size(); ++i) {
    if (i == sv.size() || sv[i] == '/') {
      const std::size_t segLen = i - segStart;
      if (segLen == 0 || segLen > 64) {
        return false;
      }
      ++segments;
      if (segments > 7) {
        return false;
      }
      segStart = i + 1;
    } else {
      const char c = sv[i];
      if (!isAsciiAlnum(c) && c != '_' && c != '-') {
        return false;
      }
    }
  }
  return segments >= 1 && segments <= 7;
}

bool isValidAccessToken(std::string_view sv) noexcept {
  if (sv.size() != 64) {
    return false;
  }
  for (char c : sv) {
    if (!isLowerHex(c)) {
      return false;
    }
  }
  return true;
}

bool isValidUtf8(std::string_view sv) noexcept {
  for (std::size_t i = 0; i < sv.size();) {
    const unsigned char c = static_cast<unsigned char>(sv[i++]);
    if (c == 0U) {
      return false;  // Reject embedded NUL.
    }
    if (c < 0x80U) {
      continue;
    }
    std::size_t extra = 0;
    std::uint32_t value = 0;
    std::uint32_t minimum = 0;
    if (c >= 0xC2U && c <= 0xDFU) {
      extra = 1;
      value = c & 0x1FU;
      minimum = 0x80U;
    } else if (c >= 0xE0U && c <= 0xEFU) {
      extra = 2;
      value = c & 0x0FU;
      minimum = 0x800U;
    } else if (c >= 0xF0U && c <= 0xF4U) {
      extra = 3;
      value = c & 0x07U;
      minimum = 0x10000U;
    } else {
      return false;
    }
    if (i + extra > sv.size()) {
      return false;
    }
    for (std::size_t j = 0; j < extra; ++j) {
      const unsigned char d = static_cast<unsigned char>(sv[i++]);
      if ((d & 0xC0U) != 0x80U) {
        return false;
      }
      value = (value << 6) | (d & 0x3FU);
    }
    if (value < minimum || value > 0x10FFFFU || (value >= 0xD800U && value <= 0xDFFFU)) {
      return false;
    }
  }
  return true;
}

Error parseProjectKey(std::string_view projectKey,
                      char* outProjectCode,
                      std::size_t outCap) noexcept {
  clearBuffer(outProjectCode, outCap);
  if (projectKey.size() < 50 || projectKey.size() > 113) {
    return Error::InvalidCredentials;
  }
  if (projectKey.substr(0, 5) != "tlp1.") {
    return Error::InvalidCredentials;
  }
  const std::size_t secondDot = projectKey.size() - 44;
  if (secondDot < 6 || projectKey[secondDot] != '.') {
    return Error::InvalidCredentials;
  }
  const std::string_view projectCode = projectKey.substr(5, secondDot - 5);
  const std::string_view secret = projectKey.substr(secondDot + 1);
  if (!isValidIdentifier(projectCode) || secret.size() != 43) {
    return Error::InvalidCredentials;
  }
  int lastSextet = -1;
  for (std::size_t i = 0; i < 43; ++i) {
    const int val = decodeBase64UrlChar(secret[i]);
    if (val < 0) {
      return Error::InvalidCredentials;
    }
    lastSextet = val;
  }
  // 32 bytes = 256 bits -> 43 Base64URL chars = 258 bits; the lowest 2 trailing bits must be 0.
  if ((lastSextet & 0x03) != 0) {
    return Error::InvalidCredentials;
  }
  if (outProjectCode == nullptr || outCap < projectCode.size() + 1) {
    return Error::BufferTooSmall;
  }
  std::memcpy(outProjectCode, projectCode.data(), projectCode.size());
  outProjectCode[projectCode.size()] = '\0';
  return Error::Ok;
}

bool isValidModelVersion(std::string_view sv, std::uint64_t maxPart) noexcept {
  if (sv.empty()) {
    return false;
  }
  std::size_t parts = 0;
  std::size_t start = 0;
  for (;;) {
    std::size_t dot = sv.find('.', start);
    if (dot == std::string_view::npos) {
      dot = sv.size();
    }
    const std::string_view part = sv.substr(start, dot - start);
    if (part.empty() || (part.size() > 1 && part.front() == '0')) {
      return false;
    }
    std::uint64_t value = 0;
    for (char c : part) {
      if (!isAsciiDigit(c)) {
        return false;
      }
      const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
      if (value > (maxPart - digit) / 10ULL) {
        return false;
      }
      value = value * 10ULL + digit;
    }
    if (++parts > 3) {
      return false;
    }
    if (dot == sv.size()) {
      return parts == 3;
    }
    start = dot + 1;
    if (start == sv.size()) {
      return false;  // Trailing dot.
    }
  }
}

bool isValidUuidV7(std::string_view sv) noexcept {
  return isValidUuidWithVersion(sv, '7');
}

bool isValidUuidV4(std::string_view sv) noexcept {
  return isValidUuidWithVersion(sv, '4');
}

bool isValidHex32(std::string_view sv) noexcept {
  if (sv.size() != 32) {
    return false;
  }
  for (char c : sv) {
    if (!isLowerHex(c)) {
      return false;
    }
  }
  return true;
}

Error formatUuidV7(std::uint64_t utcMs,
                   bool clockTrusted,
                   const std::uint8_t (&entropy10)[10],
                   char (&out37)[37]) noexcept {
  std::memset(out37, 0, sizeof(out37));
  if (!clockTrusted || !isPlausibleUtcMs(utcMs)) {
    return Error::ClockUntrusted;
  }
  std::uint8_t bytes[16]{};
  for (std::size_t i = 0; i < 6; ++i) {
    bytes[i] = static_cast<std::uint8_t>((utcMs >> (40U - i * 8U)) & 0xFFULL);
  }
  for (std::size_t i = 0; i < 10; ++i) {
    bytes[6 + i] = entropy10[i];
  }
  bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0FU) | 0x70U);
  bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3FU) | 0x80U);
  formatUuidBytes(bytes, out37);
  secureZero(bytes, sizeof(bytes));
  return Error::Ok;
}

void formatUuidV4(const std::uint8_t (&entropy16)[16], char (&out37)[37]) noexcept {
  std::uint8_t bytes[16]{};
  std::memcpy(bytes, entropy16, 16);
  bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0FU) | 0x40U);
  bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3FU) | 0x80U);
  formatUuidBytes(bytes, out37);
  secureZero(bytes, sizeof(bytes));
}

void formatHex32(const std::uint8_t (&entropy16)[16], char (&out33)[33]) noexcept {
  for (std::size_t i = 0; i < 16; ++i) {
    out33[i * 2] = kLowerHex[(entropy16[i] >> 4) & 0x0FU];
    out33[i * 2 + 1] = kLowerHex[entropy16[i] & 0x0FU];
  }
  out33[32] = '\0';
}

bool isPlausibleUtcMs(std::uint64_t utcMs) noexcept {
  return utcMs >= kMinPlausibleUtcMs && utcMs <= kMaxPlausibleUtcMs;
}

Error formatRfc3339Utc(std::uint64_t utcMs,
                       bool clockTrusted,
                       char (&out32)[32]) noexcept {
  std::memset(out32, 0, sizeof(out32));
  if (!clockTrusted || !isPlausibleUtcMs(utcMs)) {
    return Error::ClockUntrusted;
  }

  // Pure integer Gregorian civil-from-days (Howard Hinnant algorithm), 2038-safe and TZ-independent.
  const std::uint64_t totalSeconds = utcMs / 1000ULL;
  const std::uint32_t millis = static_cast<std::uint32_t>(utcMs % 1000ULL);
  std::int64_t z = static_cast<std::int64_t>(totalSeconds / 86400ULL);
  const std::uint32_t sod = static_cast<std::uint32_t>(totalSeconds % 86400ULL);
  const std::uint32_t hour = sod / 3600U;
  const std::uint32_t minute = (sod % 3600U) / 60U;
  const std::uint32_t second = sod % 60U;

  z += 719468;
  const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const std::uint64_t doe = static_cast<std::uint64_t>(z - era * 146097);
  const std::uint64_t yoe = (doe - doe / 1460ULL + doe / 36524ULL - doe / 146096ULL) / 365ULL;
  std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
  const std::uint64_t doy = doe - (365ULL * yoe + yoe / 4ULL - yoe / 100ULL);
  const std::uint64_t mp = (5ULL * doy + 2ULL) / 153ULL;
  const std::uint32_t day = static_cast<std::uint32_t>(doy - (153ULL * mp + 2ULL) / 5ULL + 1ULL);
  const std::uint32_t month = static_cast<std::uint32_t>(mp < 10ULL ? mp + 3ULL : mp - 9ULL);
  if (month <= 2U) {
    ++y;
  }
  const std::uint32_t year = static_cast<std::uint32_t>(y);

  // Format: YYYY-MM-DDTHH:MM:SS.mmmZ (24 chars + NUL).
  out32[0] = static_cast<char>('0' + (year / 1000U) % 10U);
  out32[1] = static_cast<char>('0' + (year / 100U) % 10U);
  out32[2] = static_cast<char>('0' + (year / 10U) % 10U);
  out32[3] = static_cast<char>('0' + year % 10U);
  out32[4] = '-';
  out32[5] = static_cast<char>('0' + (month / 10U) % 10U);
  out32[6] = static_cast<char>('0' + month % 10U);
  out32[7] = '-';
  out32[8] = static_cast<char>('0' + (day / 10U) % 10U);
  out32[9] = static_cast<char>('0' + day % 10U);
  out32[10] = 'T';
  out32[11] = static_cast<char>('0' + (hour / 10U) % 10U);
  out32[12] = static_cast<char>('0' + hour % 10U);
  out32[13] = ':';
  out32[14] = static_cast<char>('0' + (minute / 10U) % 10U);
  out32[15] = static_cast<char>('0' + minute % 10U);
  out32[16] = ':';
  out32[17] = static_cast<char>('0' + (second / 10U) % 10U);
  out32[18] = static_cast<char>('0' + second % 10U);
  out32[19] = '.';
  out32[20] = static_cast<char>('0' + (millis / 100U) % 10U);
  out32[21] = static_cast<char>('0' + (millis / 10U) % 10U);
  out32[22] = static_cast<char>('0' + millis % 10U);
  out32[23] = 'Z';
  out32[24] = '\0';
  return Error::Ok;
}

Error deriveDeviceKeyFromMac(const std::uint8_t (&mac6)[6],
                             std::string_view prefix,
                             char* out,
                             std::size_t outCap) noexcept {
  clearBuffer(out, outCap);
  if (!isValidIdentifier(prefix)) {
    return Error::InvalidIdentity;
  }
  const bool needsSep = (prefix.back() != '_' && prefix.back() != '-');
  const std::size_t totalLen = prefix.size() + (needsSep ? 1U : 0U) + 12U;
  if (totalLen > 64U) {
    return Error::InvalidIdentity;
  }
  if (out == nullptr || outCap < totalLen + 1) {
    return Error::BufferTooSmall;
  }
  std::size_t pos = 0;
  std::memcpy(out, prefix.data(), prefix.size());
  pos += prefix.size();
  if (needsSep) {
    out[pos++] = '_';
  }
  for (std::size_t i = 0; i < 6; ++i) {
    out[pos++] = kUpperHex[(mac6[i] >> 4) & 0x0FU];
    out[pos++] = kUpperHex[mac6[i] & 0x0FU];
  }
  out[pos] = '\0';
  return Error::Ok;
}

// --- Client ID and Topic Builders ---

Error buildClientId(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  clearBuffer(out, outCap);
  if (!isValidRoutingIdentity(routing)) {
    return Error::InvalidIdentity;
  }
  // Format: tl-esp-<projectCode>-<deviceKey>
  const std::size_t totalLen = 7 + routing.projectCode.size() + 1 + routing.deviceKey.size();
  if (totalLen > kMaxClientIdBytes) {
    return Error::TooLarge;
  }
  if (out == nullptr || outCap < totalLen + 1) {
    return Error::BufferTooSmall;
  }
  BufferWriter w(out, outCap - 1);
  w.append("tl-esp-");
  w.append(routing.projectCode);
  w.put('-');
  w.append(routing.deviceKey);
  if (w.overflowed) {
    clearBuffer(out, outCap);
    return Error::BufferTooSmall;
  }
  w.finalize();
  return Error::Ok;
}

Error buildPropertyReportTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "up/property/report", out, outCap);
}

Error buildPropertySetTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "down/property/set", out, outCap);
}

Error buildPropertySetReplyTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "up/property/set/reply", out, outCap);
}

Error buildPropertyGetTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "up/property/get", out, outCap);
}

Error buildPropertyGetReplyTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "down/property/get/reply", out, outCap);
}

Error buildEventReportTopic(const RoutingIdentity& routing,
                            std::string_view eventKey,
                            char* out,
                            std::size_t outCap) noexcept {
  clearBuffer(out, outCap);
  if (!isValidRoutingIdentity(routing)) {
    return Error::InvalidIdentity;
  }
  if (!isValidIdentifier(eventKey)) {
    return Error::InvalidTopic;
  }
  return buildTwoPartTopic(routing, "up/event/", eventKey, "", out, outCap);
}

Error buildCommandDownlinkWildcardTopic(const RoutingIdentity& routing,
                                        char* out,
                                        std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "down/command/+", out, outCap);
}

Error buildCommandReplyTopic(const RoutingIdentity& routing,
                             std::string_view commandId,
                             char* out,
                             std::size_t outCap) noexcept {
  clearBuffer(out, outCap);
  if (!isValidRoutingIdentity(routing)) {
    return Error::InvalidIdentity;
  }
  if (!isValidUuidV7(commandId)) {
    return Error::InvalidId;
  }
  return buildTwoPartTopic(routing, "up/command/", commandId, "/reply", out, outCap);
}

Error buildDataUplinkTopic(const RoutingIdentity& routing,
                           std::string_view streamSuffix,
                           char* out,
                           std::size_t outCap) noexcept {
  clearBuffer(out, outCap);
  if (!isValidRoutingIdentity(routing)) {
    return Error::InvalidIdentity;
  }
  if (!isValidDataStreamSuffix(streamSuffix)) {
    return Error::InvalidTopic;
  }
  return buildTwoPartTopic(routing, "up/data/", streamSuffix, "", out, outCap);
}

Error buildDataDownlinkTopic(const RoutingIdentity& routing,
                             std::string_view streamSuffix,
                             char* out,
                             std::size_t outCap) noexcept {
  clearBuffer(out, outCap);
  if (!isValidRoutingIdentity(routing)) {
    return Error::InvalidIdentity;
  }
  if (!isValidDataStreamSuffix(streamSuffix)) {
    return Error::InvalidTopic;
  }
  return buildTwoPartTopic(routing, "down/data/", streamSuffix, "", out, outCap);
}

Error buildRuntimeLogTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "up/log", out, outCap);
}

Error buildTimeRequestTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "up/time/request", out, outCap);
}

Error buildTimeReplyTopic(const RoutingIdentity& routing, char* out, std::size_t outCap) noexcept {
  return buildTopicWithSuffix(routing, "down/time/reply", out, outCap);
}

// --- JSON validation and escaping ---

Error validateJson(std::string_view json) noexcept {
  if (json.size() > kMaxJsonBytes) {
    return Error::TooLarge;
  }
  JsonParseOptions opts{};
  StrictJsonParser parser(json, opts, nullptr, nullptr);
  return parser.parse() ? Error::Ok : Error::InvalidJson;
}

Error escapeJsonString(std::string_view input,
                       char* out,
                       std::size_t outCap,
                       std::size_t* outLen) noexcept {
  clearBuffer(out, outCap);
  if (outLen != nullptr) {
    *outLen = 0;
  }
  if (!isValidUtf8(input)) {
    return Error::InvalidMessage;
  }
  if (out == nullptr || outCap == 0) {
    return Error::BufferTooSmall;
  }
  BufferWriter w(out, outCap - 1);
  w.appendJsonEscaped(input);
  if (w.overflowed) {
    clearBuffer(out, outCap);
    return Error::BufferTooSmall;
  }
  w.finalize();
  if (outLen != nullptr) {
    *outLen = w.len;
  }
  return Error::Ok;
}

// --- Uplink Encoders ---

Error encodePropertyReport(const RoutingIdentity& routing,
                           std::string_view messageId,
                           std::uint64_t utcMs,
                           bool clockTrusted,
                           std::string_view payloadJson,
                           std::string_view modelVersion,
                           OutboundMessage& out) noexcept {
  out.clear();
  auto fail = [&](Error err) noexcept -> Error {
    out.clear();
    return err;
  };

  Error err = buildPropertyReportTopic(routing, out.topic, sizeof(out.topic));
  if (err != Error::Ok) {
    return fail(err);
  }
  if (!isValidUuidV7(messageId)) {
    return fail(Error::InvalidId);
  }
  char occurredAt[32]{};
  err = formatRfc3339Utc(utcMs, clockTrusted, occurredAt);
  if (err != Error::Ok) {
    return fail(err);
  }
  if (!modelVersion.empty() && !isValidModelVersion(modelVersion, kMaxPropertyModelVersionPart)) {
    return fail(Error::InvalidVersion);
  }
  if (payloadJson.size() > kMaxJsonBytes) {
    return fail(Error::TooLarge);
  }

  BufferWriter w(out.payload, kMaxJsonBytes);
  w.append("{\"messageId\":\"");
  w.append(messageId);
  w.append("\",\"occurredAt\":\"");
  w.append(occurredAt);
  w.put('"');
  if (!modelVersion.empty()) {
    w.append(",\"modelVersion\":\"");
    w.append(modelVersion);
    w.put('"');
  }
  w.append(",\"payload\":");

  JsonParseOptions opts{};
  opts.requireRootObject = true;
  opts.requireTopLevelPropertyKeys = true;
  opts.minTopLevelKeys = 1;
  opts.maxTopLevelKeys = kMaxPropertyKeys;
  StrictJsonParser parser(payloadJson, opts, &w, nullptr);
  if (!parser.parse()) {
    return fail(Error::InvalidJson);
  }

  w.put('}');
  if (w.overflowed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  out.payloadLen = w.len;
  out.qos = 1;
  out.retained = false;
  return Error::Ok;
}

Error encodeEventReport(const RoutingIdentity& routing,
                        std::string_view eventKey,
                        std::string_view messageId,
                        std::uint64_t utcMs,
                        bool clockTrusted,
                        std::string_view modelVersion,
                        std::string_view paramsJson,
                        OutboundMessage& out) noexcept {
  out.clear();
  auto fail = [&](Error err) noexcept -> Error {
    out.clear();
    return err;
  };

  Error err = buildEventReportTopic(routing, eventKey, out.topic, sizeof(out.topic));
  if (err != Error::Ok) {
    return fail(err);
  }
  if (!isValidUuidV7(messageId)) {
    return fail(Error::InvalidId);
  }
  char occurredAt[32]{};
  err = formatRfc3339Utc(utcMs, clockTrusted, occurredAt);
  if (err != Error::Ok) {
    return fail(err);
  }
  if (!isValidModelVersion(modelVersion, kMaxEventModelVersionPart)) {
    return fail(Error::InvalidVersion);
  }
  if (paramsJson.size() > kMaxJsonBytes) {
    return fail(Error::TooLarge);
  }

  BufferWriter w(out.payload, kMaxJsonBytes);
  w.append("{\"messageId\":\"");
  w.append(messageId);
  w.append("\",\"modelVersion\":\"");
  w.append(modelVersion);
  w.append("\",\"occurredAt\":\"");
  w.append(occurredAt);
  w.append("\",\"params\":");

  JsonParseOptions opts{};
  opts.maxNodes = 0;  // Bounded by kMaxJsonBytes + explicit event depth/member/array caps.
  opts.requireRootObject = true;
  opts.eventParamsMode = true;
  StrictJsonParser parser(paramsJson, opts, &w, nullptr);
  if (!parser.parse()) {
    return fail(Error::InvalidJson);
  }

  w.put('}');
  if (w.overflowed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  out.payloadLen = w.len;
  out.qos = 1;
  out.retained = false;
  return Error::Ok;
}

Error encodePropertyGet(const RoutingIdentity& routing,
                        std::string_view requestIdHex32,
                        const std::string_view* keys,
                        std::size_t keyCount,
                        OutboundMessage& out) noexcept {
  out.clear();
  auto fail = [&](Error err) noexcept -> Error {
    out.clear();
    return err;
  };

  const Error err = buildPropertyGetTopic(routing, out.topic, sizeof(out.topic));
  if (err != Error::Ok) {
    return fail(err);
  }
  if (!isValidHex32(requestIdHex32)) {
    return fail(Error::InvalidId);
  }
  if (keyCount > 0) {
    if (keys == nullptr) {
      return fail(Error::InvalidMessage);
    }
    if (keyCount > kMaxPropertyGetKeysHardLimit) {
      return fail(Error::TooLarge);
    }
    for (std::size_t i = 0; i < keyCount; ++i) {
      if (!isValidPropertyKey(keys[i])) {
        return fail(Error::InvalidMessage);
      }
      for (std::size_t j = 0; j < i; ++j) {
        if (keys[i] == keys[j]) {
          return fail(Error::InvalidMessage);
        }
      }
    }
  }

  BufferWriter w(out.payload, kMaxJsonBytes);
  w.append("{\"requestId\":\"");
  w.append(requestIdHex32);
  w.put('"');
  if (keyCount > 0) {
    w.append(",\"keys\":[");
    for (std::size_t i = 0; i < keyCount; ++i) {
      if (i > 0) {
        w.put(',');
      }
      w.put('"');
      w.append(keys[i]);
      w.put('"');
    }
    w.put(']');
  }
  w.put('}');
  if (w.overflowed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  out.payloadLen = w.len;
  out.qos = 1;
  out.retained = false;
  return Error::Ok;
}

Error encodeCommandReply(const RoutingIdentity& routing,
                         std::string_view commandId,
                         std::string_view messageId,
                         std::uint64_t utcMs,
                         bool clockTrusted,
                         ReplyStatus status,
                         std::string_view outputJson,
                         std::string_view errorCode,
                         std::string_view errorMessage,
                         OutboundMessage& out) noexcept {
  return encodeReplyCommon(routing, false, commandId, messageId, utcMs, clockTrusted,
                           status, outputJson, errorCode, errorMessage, out);
}

Error encodePropertySetReply(const RoutingIdentity& routing,
                             std::string_view requestId,
                             std::string_view messageId,
                             std::uint64_t utcMs,
                             bool clockTrusted,
                             ReplyStatus status,
                             std::string_view outputJson,
                             std::string_view errorCode,
                             std::string_view errorMessage,
                             OutboundMessage& out) noexcept {
  return encodeReplyCommon(routing, true, requestId, messageId, utcMs, clockTrusted,
                           status, outputJson, errorCode, errorMessage, out);
}

Error encodeTimeRequest(const RoutingIdentity& routing,
                        std::string_view nonceHex32,
                        OutboundMessage& out) noexcept {
  out.clear();
  auto fail = [&](Error err) noexcept -> Error {
    out.clear();
    return err;
  };

  const Error err = buildTimeRequestTopic(routing, out.topic, sizeof(out.topic));
  if (err != Error::Ok) {
    return fail(err);
  }
  if (!isValidHex32(nonceHex32)) {
    return fail(Error::InvalidId);
  }

  BufferWriter w(out.payload, kMaxJsonBytes);
  w.append("{\"requestId\":\"");
  w.append(nonceHex32);
  w.append("\"}");
  if (w.overflowed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  out.payloadLen = w.len;
  out.qos = 1;
  out.retained = false;
  return Error::Ok;
}

Error encodeRuntimeLog(const RoutingIdentity& routing,
                       std::string_view messageId,
                       std::string_view bootIdUuid4,
                       std::uint64_t sequence,
                       std::uint64_t uptimeMs,
                       LogLevel level,
                       std::string_view component,
                       std::string_view message,
                       OutboundMessage& out) noexcept {
  out.clear();
  auto fail = [&](Error err) noexcept -> Error {
    out.clear();
    return err;
  };

  const Error err = buildRuntimeLogTopic(routing, out.topic, sizeof(out.topic));
  if (err != Error::Ok) {
    return fail(err);
  }
  if ((!isValidUuidV4(messageId) && !isValidUuidV7(messageId)) || !isValidUuidV4(bootIdUuid4)) {
    return fail(Error::InvalidId);
  }
  const char* levelText = logLevelName(level);
  if (levelText == nullptr || sequence > kMaxSignedInt64 || uptimeMs > kMaxSignedInt64 ||
      !isValidLogComponent(component) || message.empty() ||
      message.size() > kMaxLogMessageBytes || !isValidUtf8(message)) {
    return fail(Error::InvalidMessage);
  }
  for (std::size_t i = 0; i < message.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(message[i]);
    if (c == 0x7FU || (c < 0x20U && c != '\n' && c != '\t')) {
      return fail(Error::InvalidMessage);
    }
  }

  BufferWriter w(out.payload, kMaxJsonBytes);
  w.append("{\"messageId\":\"");
  w.append(messageId);
  w.append("\",\"bootId\":\"");
  w.append(bootIdUuid4);
  w.append("\",\"entries\":[{\"sequence\":\"");
  w.appendUint64(sequence);
  w.append("\",\"uptimeMs\":\"");
  w.appendUint64(uptimeMs);
  w.append("\",\"occurredAt\":null,\"level\":\"");
  w.append(levelText);
  w.append("\",\"component\":\"");
  w.append(component);
  w.append("\",\"message\":");
  w.appendJsonEscaped(message);
  w.append("}]}");

  if (w.overflowed) {
    return fail(Error::TooLarge);
  }
  w.finalize();
  out.payloadLen = w.len;
  out.qos = 1;
  out.retained = false;
  return Error::Ok;
}

// --- Downlink Parser ---

Error parseDownlink(const RoutingIdentity& routing,
                    std::string_view topic,
                    std::string_view json,
                    DownlinkMessage& out) noexcept {
  out.clear();
  auto fail = [&](Error err) noexcept -> Error {
    out.clear();
    return err;
  };

  if (!isValidRoutingIdentity(routing)) {
    return fail(Error::InvalidIdentity);
  }
  std::string_view suffix;
  if (!matchDownlinkTopicPrefix(routing, topic, suffix)) {
    return fail(Error::UnsupportedTopic);
  }

  enum class RouteType : std::uint8_t {
    TimeReply,
    Command,
    PropertySet,
    PropertyGetReply
  };
  RouteType routeType = RouteType::TimeReply;
  std::string_view commandIdFromTopic;

  if (suffix == "time/reply") {
    routeType = RouteType::TimeReply;
  } else if (suffix.size() >= 8 && suffix.substr(0, 8) == "command/") {
    routeType = RouteType::Command;
    commandIdFromTopic = suffix.substr(8);
  } else if (suffix == "property/set") {
    routeType = RouteType::PropertySet;
  } else if (suffix == "property/get/reply") {
    routeType = RouteType::PropertyGetReply;
  } else {
    return fail(Error::UnsupportedTopic);
  }

  if (json.size() > kMaxJsonBytes) {
    return fail(Error::TooLarge);
  }

  DownlinkFields fields{};
  fields.capture = true;
  fields.checkPropertiesObject = (routeType == RouteType::PropertySet);

  {
    JsonParseOptions opts{};
    opts.requireRootObject = true;
    StrictJsonParser parser(json, opts, nullptr, &fields);
    if (!parser.parse()) {
      return fail(Error::InvalidJson);
    }
  }

  if (routeType == RouteType::TimeReply) {
    if (fields.topLevelCount != 3 || !fields.hasRequestId || !fields.requestIdIsString ||
        !fields.hasServerTimeMs || !fields.serverTimeMsIsNumber || !fields.hasResolutionMs ||
        !fields.resolutionMsIsNumber) {
      return fail(Error::InvalidMessage);
    }
    char nonce[33]{};
    std::size_t nonceLen = 0;
    const std::string_view rawNonce = json.substr(fields.requestIdStart, fields.requestIdLen);
    if (!decodeJsonStringContent(rawNonce, nonce, 32, nonceLen) ||
        !isValidHex32(std::string_view(nonce, nonceLen))) {
      return fail(Error::InvalidMessage);
    }
    if (fields.serverTimeMs.negative || !fields.serverTimeMs.isInteger ||
        !isPlausibleUtcMs(fields.serverTimeMs.absIntValue)) {
      return fail(Error::InvalidMessage);
    }
    if (fields.resolutionMs.negative || !fields.resolutionMs.isInteger ||
        fields.resolutionMs.absIntValue != 1ULL) {
      return fail(Error::InvalidMessage);
    }
    out.kind = DownlinkKind::TimeReply;
    out.serverTimeMs = fields.serverTimeMs.absIntValue;
    std::memcpy(out.requestId, nonce, 32);
    out.requestId[32] = '\0';
    return Error::Ok;
  }

  if (routeType == RouteType::PropertyGetReply) {
    if (fields.hasRequestId) {
      if (!fields.requestIdIsString) {
        return fail(Error::InvalidMessage);
      }
      char reqId[33]{};
      std::size_t reqIdLen = 0;
      const std::string_view rawReq = json.substr(fields.requestIdStart, fields.requestIdLen);
      if (!decodeJsonStringContent(rawReq, reqId, 32, reqIdLen) ||
          !isValidHex32(std::string_view(reqId, reqIdLen))) {
        return fail(Error::InvalidMessage);
      }
      std::memcpy(out.requestId, reqId, 32);
      out.requestId[32] = '\0';
    }
    out.kind = DownlinkKind::PropertyGetReply;
    std::memcpy(out.body, json.data(), json.size());
    out.body[json.size()] = '\0';
    out.bodyLen = json.size();
    return Error::Ok;
  }

  // Command and PropertySet share targetDeviceKey and optional attempt checks.
  if (!fields.hasTargetDeviceKey || !fields.targetDeviceKeyIsString) {
    return fail(Error::WrongDevice);
  }
  const std::string_view rawTarget =
      json.substr(fields.targetDeviceKeyStart, fields.targetDeviceKeyLen);
  if (!jsonStringEqualsAscii(rawTarget, fields.targetDeviceKeyHasEscape, routing.deviceKey)) {
    return fail(Error::WrongDevice);
  }

  std::uint32_t attemptVal = 0;
  if (fields.hasAttempt) {
    if (!fields.attemptIsNumber || fields.attempt.negative || !fields.attempt.isInteger ||
        fields.attempt.absIntValue < 1ULL ||
        fields.attempt.absIntValue > kMaxPropertyModelVersionPart) {
      return fail(Error::InvalidMessage);
    }
    attemptVal = static_cast<std::uint32_t>(fields.attempt.absIntValue);
  }

  if (routeType == RouteType::Command) {
    if (!fields.hasCommandKey || !fields.commandKeyIsString || !fields.hasInput ||
        !fields.inputIsObject) {
      return fail(Error::InvalidMessage);
    }
    char cmdKey[65]{};
    std::size_t cmdKeyLen = 0;
    const std::string_view rawCmdKey = json.substr(fields.commandKeyStart, fields.commandKeyLen);
    if (!decodeJsonStringContent(rawCmdKey, cmdKey, 64, cmdKeyLen) ||
        !isValidPropertyKey(std::string_view(cmdKey, cmdKeyLen))) {
      return fail(Error::InvalidMessage);
    }
    if (!isValidUuidV7(commandIdFromTopic)) {
      return fail(Error::InvalidId);
    }

    const std::string_view inputSlice =
        json.substr(fields.inputStart, fields.inputEnd - fields.inputStart);
    if (!compactDownlinkObjectSlice(inputSlice, false, out.body, out.bodyLen)) {
      return fail(Error::InvalidMessage);
    }

    out.kind = DownlinkKind::Command;
    std::memcpy(out.requestId, commandIdFromTopic.data(), 36);
    out.requestId[36] = '\0';
    std::memcpy(out.commandKey, cmdKey, cmdKeyLen);
    out.commandKey[cmdKeyLen] = '\0';
    out.attempt = attemptVal;
    return Error::Ok;
  }

  // PropertySet
  if (!fields.hasProperties || !fields.propertiesIsValidObject) {
    return fail(Error::InvalidMessage);
  }
  if (!fields.hasRequestId || !fields.requestIdIsString) {
    return fail(Error::InvalidId);
  }
  char reqId[37]{};
  std::size_t reqIdLen = 0;
  const std::string_view rawReqId = json.substr(fields.requestIdStart, fields.requestIdLen);
  if (!decodeJsonStringContent(rawReqId, reqId, 36, reqIdLen) ||
      !isValidUuidV7(std::string_view(reqId, reqIdLen))) {
    return fail(Error::InvalidId);
  }

  const std::string_view propsSlice =
      json.substr(fields.propertiesStart, fields.propertiesEnd - fields.propertiesStart);
  if (!compactDownlinkObjectSlice(propsSlice, true, out.body, out.bodyLen)) {
    return fail(Error::InvalidMessage);
  }

  out.kind = DownlinkKind::PropertySet;
  std::memcpy(out.requestId, reqId, 36);
  out.requestId[36] = '\0';
  out.attempt = attemptVal;
  return Error::Ok;
}

}  // namespace thingslink::esp
