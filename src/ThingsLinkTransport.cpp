#include "ThingsLinkTransport.h"

#include <cstring>
#include <new>

#if defined(ARDUINO_ARCH_ESP32)
#include <mbedtls/x509.h>
#if __has_include(<esp_crt_bundle.h>)
#include <esp_crt_bundle.h>
#define THINGSLINK_HAS_ESP_CRT_BUNDLE 1
#else
#define THINGSLINK_HAS_ESP_CRT_BUNDLE 0
#endif
#endif

namespace thingslink::esp {
namespace {

int hexDigitValue(char c) noexcept {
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

bool hasOnlyValidHostChars(std::string_view host) noexcept {
  if (host.empty()) {
    return false;
  }
  for (char ch : host) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c <= 0x20U || c >= 0x7FU || c == '/' || c == ':' || c == '@' || c == '?' || c == '#' ||
        c == '\\' || c == '%') {
      return false;
    }
  }
  return true;
}

bool isValidHostString(const char* host) noexcept {
  if (host == nullptr) {
    return false;
  }
  const std::string_view view(host);
  return !view.empty() && view.size() <= kMaxHostBytes && hasOnlyValidHostChars(view);
}

bool isNonEmptyBounded(const char* str, std::size_t maxLen) noexcept {
  if (str == nullptr) {
    return false;
  }
  const std::size_t len = std::strlen(str);
  return len > 0 && len <= maxLen;
}

}  // namespace

bool isValidMqttWebsocketPath(std::string_view path) noexcept {
  if (path.empty() || path.size() > kMaxWebsocketPathBytes || path.front() != '/') {
    return false;
  }
  for (std::size_t i = 0; i < path.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(path[i]);
    if (c <= 0x20U || c >= 0x7FU || c == '?' || c == '#' || c == '\\' || c == '@') {
      return false;
    }
    if (c == '%') {
      if (i + 2U >= path.size()) {
        return false;
      }
      const int hi = hexDigitValue(path[i + 1U]);
      const int lo = hexDigitValue(path[i + 2U]);
      if (hi < 0 || lo < 0) {
        return false;
      }
      const unsigned char decoded = static_cast<unsigned char>((hi << 4) | lo);
      if (decoded <= 0x1FU || (decoded >= 0x7FU && decoded <= 0x9FU)) {
        return false;
      }
      i += 2U;
    }
  }
  return true;
}

Error parseMqttWssUri(std::string_view uri, ParsedMqttWssEndpoint& out) noexcept {
  out.clear();
  // Exact lowercase "wss://" required; never silently downgrade ws:// or accept mixed-case schemes.
  if (uri.size() < 7U || uri.substr(0, 6) != "wss://") {
    return Error::InvalidArgument;
  }
  for (char ch : uri) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c <= 0x20U || c >= 0x7FU || c == '@' || c == '?' || c == '#' || c == '\\') {
      return Error::InvalidArgument;
    }
  }

  const std::string_view rest = uri.substr(6);
  const std::size_t slashPos = rest.find('/');
  const std::string_view authority =
      (slashPos == std::string_view::npos) ? rest : rest.substr(0, slashPos);
  const std::string_view rawPath =
      (slashPos == std::string_view::npos) ? std::string_view{} : rest.substr(slashPos);
  if (authority.empty()) {
    return Error::InvalidArgument;
  }

  std::string_view host = authority;
  std::uint16_t port = kDefaultMqttWssPort;
  const std::size_t colonPos = authority.find(':');
  if (colonPos != std::string_view::npos) {
    if (authority.find(':', colonPos + 1U) != std::string_view::npos) {
      return Error::InvalidArgument;
    }
    host = authority.substr(0, colonPos);
    const std::string_view portStr = authority.substr(colonPos + 1U);
    if (portStr.empty() || portStr.size() > 5U || portStr.front() == '0') {
      return Error::InvalidArgument;
    }
    std::uint32_t portVal = 0U;
    for (char ch : portStr) {
      if (ch < '0' || ch > '9') {
        return Error::InvalidArgument;
      }
      portVal = portVal * 10U + static_cast<std::uint32_t>(ch - '0');
    }
    if (portVal == 0U || portVal > 65535U) {
      return Error::InvalidArgument;
    }
    port = static_cast<std::uint16_t>(portVal);
  }

  if (!hasOnlyValidHostChars(host)) {
    return Error::InvalidArgument;
  }
  if (host.size() > kMaxHostBytes) {
    return Error::TooLarge;
  }

  const std::string_view effectivePath =
      rawPath.empty() ? std::string_view(kDefaultMqttWssPath) : rawPath;
  if (effectivePath.size() > kMaxWebsocketPathBytes) {
    return Error::TooLarge;
  }
  if (!isValidMqttWebsocketPath(effectivePath)) {
    return Error::InvalidArgument;
  }

  std::memcpy(out.host, host.data(), host.size());
  out.host[host.size()] = '\0';
  out.port = port;
  std::memcpy(out.path, effectivePath.data(), effectivePath.size());
  out.path[effectivePath.size()] = '\0';
  return Error::Ok;
}

Error validateMqttConnectConfig(const MqttConnectConfig& cfg) noexcept {
  if (!isValidHostString(cfg.host) || cfg.port == 0U) {
    return Error::InvalidArgument;
  }
  if (!isNonEmptyBounded(cfg.clientId, kMaxClientIdBytes)) {
    return Error::InvalidIdentity;
  }
  if (!isNonEmptyBounded(cfg.username, kMaxAccessTokenBytes + 65) ||
      !isNonEmptyBounded(cfg.password, kMaxProjectKeyBytes)) {
    return Error::InvalidCredentials;
  }
  if (cfg.keepAliveSec == 0U || cfg.networkTimeoutMs == 0U) {
    return Error::InvalidArgument;
  }
  if (cfg.transportMode != TransportMode::MqttTls &&
      cfg.transportMode != TransportMode::MqttWss) {
    return Error::InvalidArgument;
  }
  if (cfg.transportMode == TransportMode::MqttWss) {
    if (!cfg.useTls) {
      return Error::TlsFailed;
    }
    if (cfg.websocketPath != nullptr && cfg.websocketPath[0] != '\0' &&
        !isValidMqttWebsocketPath(std::string_view(cfg.websocketPath))) {
      return Error::InvalidArgument;
    }
  }
  if (cfg.useTls && !cfg.allowInsecureSkipVerify &&
      cfg.caCertPem != nullptr && cfg.caCertPem[0] == '\0') {
    return Error::TlsFailed;
  }
  return Error::Ok;
}

ClassifiedTransportError classifyEspMqttError(const EspMqttErrorInfo& info) noexcept {
  ClassifiedTransportError out{};
  out.eventType = TransportEventType::Disconnected;
  out.nativeCode = 0;

  if (info.errorKind == EspMqttErrorKind::ConnectionRefused) {
    out.nativeCode = info.connectReturnCode;
    if (info.connectReturnCode == kMqttConnRefuseBadUsername ||
        info.connectReturnCode == kMqttConnRefuseNotAuthorized) {
      out.eventType = TransportEventType::AuthRejected;
    }
    return out;
  }

  if (info.errorKind == EspMqttErrorKind::TcpTransport && info.useTls) {
    // Only X.509 certificate verification / PEM parse failures halt auto-reconnect as TlsFailed.
    // Transient DNS, connect/handshake timeout, and peer close_notify fall back to Disconnected.
    const bool certVerifyFailed =
        (info.espTlsCertVerifyFlags != 0) ||
        (info.espTlsStackErr == kMbedtlsErrX509CertVerifyFailed) ||
        (info.espTlsStackErr == -kMbedtlsErrX509CertVerifyFailed) ||
        (info.espTlsStackErr == kMbedtlsErrX509InvalidFormat) ||
        (info.espTlsStackErr == -kMbedtlsErrX509InvalidFormat) ||
        (info.espTlsLastEspErr == kEspErrMbedtlsX509CrtParseFailed) ||
        (info.espTlsLastEspErr == kEspErrMbedtlsCertPartlyOk);
    if (certVerifyFailed) {
      out.eventType = TransportEventType::TlsFailed;
      out.nativeCode = (info.espTlsCertVerifyFlags != 0)
                           ? info.espTlsCertVerifyFlags
                           : ((info.espTlsStackErr != 0) ? info.espTlsStackErr
                                                         : info.espTlsLastEspErr);
      return out;
    }
  }

  if (info.espTransportSockErrno != 0) {
    out.nativeCode = info.espTransportSockErrno;
  } else if (info.espTlsStackErr != 0) {
    out.nativeCode = info.espTlsStackErr;
  } else {
    out.nativeCode = info.espTlsLastEspErr;
  }
  return out;
}

bool isBearSslCertVerifyError(int bearSslErr) noexcept {
  // BearSSL X.509 verification/parse/expiry/hostname errors occupy 33..63 (after BR_ERR_X509_OK=32).
  return bearSslErr >= 33 && bearSslErr <= 63;
}

void MqttFragmentAssembler::reset() noexcept {
  active_ = false;
  packetId_ = 0;
  totalLen_ = 0;
  receivedLen_ = 0;
  topicLen_ = 0;
  topic_[0] = '\0';
}

MqttFragmentAssembler::Result MqttFragmentAssembler::pushFragment(
    int packetId,
    std::string_view topic,
    const std::uint8_t* data,
    std::size_t dataLen,
    std::size_t offset,
    std::size_t totalLen) noexcept {
  auto reject = [&]() noexcept -> Result {
    reset();
    return Result::Rejected;
  };

  if (totalLen > kMaxJsonBytes || offset > totalLen || dataLen > (totalLen - offset)) {
    return reject();
  }
  if (dataLen > 0 && data == nullptr) {
    return reject();
  }
  if (topic.size() > kMaxTopicBytes || topic.find('\0') != std::string_view::npos) {
    return reject();
  }

  if (offset == 0) {
    if (topic.empty() || active_) {
      return reject();
    }
    reset();
    packetId_ = packetId;
    totalLen_ = totalLen;
    receivedLen_ = 0;
    topicLen_ = topic.size();
    std::memcpy(topic_, topic.data(), topicLen_);
    topic_[topicLen_] = '\0';
    active_ = true;
  } else {
    if (!active_ || packetId != packetId_ || totalLen != totalLen_ || offset != receivedLen_) {
      return reject();
    }
    if (!topic.empty() && topic != std::string_view(topic_, topicLen_)) {
      return reject();
    }
  }

  if (dataLen > 0) {
    std::memcpy(payload_ + receivedLen_, data, dataLen);
    receivedLen_ += dataLen;
  }

  if (receivedLen_ == totalLen_) {
    active_ = false;
    return Result::Complete;
  }
  return Result::Incomplete;
}

// --- Pure C++17 MQTT 3.1.1 QoS 0/1 Stream Transport Engine ---

namespace {

std::size_t encodeMqttRemainingLength(std::size_t value, std::uint8_t out[4]) noexcept {
  std::size_t count = 0;
  do {
    std::uint8_t digit = static_cast<std::uint8_t>(value & 0x7FU);
    value >>= 7;
    if (value > 0U) {
      digit |= 0x80U;
    }
    out[count++] = digit;
  } while (value > 0U && count < 4U);
  return count;
}

bool writeMqttUtf8String(IByteStream& stream, std::string_view sv) noexcept {
  if (sv.size() > 65535U) {
    return false;
  }
  const std::uint8_t lenBe[2] = {
      static_cast<std::uint8_t>((sv.size() >> 8) & 0xFFU),
      static_cast<std::uint8_t>(sv.size() & 0xFFU),
  };
  if (!stream.writeAll(lenBe, sizeof(lenBe))) {
    return false;
  }
  if (!sv.empty()) {
    return stream.writeAll(reinterpret_cast<const std::uint8_t*>(sv.data()), sv.size());
  }
  return true;
}

}  // namespace

std::uint16_t StreamMqttTransport::allocatePacketId() noexcept {
  std::uint16_t pid = nextPacketId_++;
  if (nextPacketId_ == 0U) {
    nextPacketId_ = 1U;
  }
  if (pid == 0U) {
    pid = 1U;
    nextPacketId_ = 2U;
  }
  return pid;
}

void StreamMqttTransport::resetRxState() noexcept {
  rxState_ = RxState::FixedHeader;
  rxFixedHeader_ = 0U;
  rxRemLen_ = 0U;
  rxRemLenShift_ = 0U;
  rxRemLenBytes_ = 0U;
  rxPayloadRead_ = 0U;
}

void StreamMqttTransport::failAndEmitDisconnect(TransportEventCallback cb,
                                                void* ctx,
                                                int nativeCode) noexcept {
  if (stream_ != nullptr) {
    stream_->close();
  }
  connected_ = false;
  awaitingConnack_ = false;
  pingOutstanding_ = false;
  pendingDisconnect_ = false;
  resetRxState();
  if (cb != nullptr) {
    TransportEvent ev{};
    ev.type = TransportEventType::Disconnected;
    ev.nativeCode = nativeCode;
    cb(ev, ctx);
  }
}

Error StreamMqttTransport::connect(const MqttConnectConfig& cfg) noexcept {
  // StreamMqttTransport (ESP8266/8285 BearSSL stream engine) does not implement MQTT over WSS;
  // fail-closed immediately rather than silently downgrading to TCP/TLS or plaintext ws://.
  if (cfg.transportMode == TransportMode::MqttWss) {
    return Error::Unsupported;
  }
  const Error validErr = validateMqttConnectConfig(cfg);
  if (validErr != Error::Ok) {
    return validErr;
  }
  if (stream_ == nullptr) {
    return Error::Unsupported;
  }

  disconnect();

  const Error streamErr = stream_->connect(
      cfg.host, cfg.port, cfg.useTls, cfg.caCertPem,
      cfg.allowInsecureSkipVerify, cfg.networkTimeoutMs);
  if (streamErr != Error::Ok) {
    stream_->close();
    return streamErr;
  }

  const std::string_view clientIdView(cfg.clientId);
  const std::string_view userView(cfg.username);
  const std::string_view passView(cfg.password);

  // Variable header (10 bytes) + 3 length-prefixed UTF-8 strings.
  const std::size_t remainingLen =
      10U + (2U + clientIdView.size()) + (2U + userView.size()) + (2U + passView.size());
  if (remainingLen > 268435455U) {
    stream_->close();
    return Error::TooLarge;
  }

  std::uint8_t header[15]{};
  header[0] = 0x10U;  // CONNECT
  const std::size_t rlBytes = encodeMqttRemainingLength(remainingLen, header + 1);
  std::size_t off = 1U + rlBytes;
  header[off++] = 0x00U;
  header[off++] = 0x04U;
  header[off++] = 'M';
  header[off++] = 'Q';
  header[off++] = 'T';
  header[off++] = 'T';
  header[off++] = 0x04U;  // MQTT 3.1.1
  header[off++] = static_cast<std::uint8_t>(0xC0U | (cfg.cleanSession ? 0x02U : 0x00U));
  header[off++] = static_cast<std::uint8_t>((cfg.keepAliveSec >> 8) & 0xFFU);
  header[off++] = static_cast<std::uint8_t>(cfg.keepAliveSec & 0xFFU);

  const bool wrote =
      stream_->writeAll(header, off) &&
      writeMqttUtf8String(*stream_, clientIdView) &&
      writeMqttUtf8String(*stream_, userView) &&
      writeMqttUtf8String(*stream_, passView);
  secureZero(header, sizeof(header));

  if (!wrote) {
    stream_->close();
    return Error::TransportFailed;
  }

  const std::uint64_t nowMs = stream_->monotonicMs();
  cleanSession_ = cfg.cleanSession;
  keepAliveMs_ = static_cast<std::uint64_t>(cfg.keepAliveSec) * 1000ULL;
  networkTimeoutMs_ = cfg.networkTimeoutMs;
  connectStartedMs_ = nowMs;
  lastTxMs_ = nowMs;
  lastRxMs_ = nowMs;
  pingSentMs_ = 0ULL;
  pingOutstanding_ = false;
  pendingDisconnect_ = false;
  connected_ = false;
  awaitingConnack_ = true;
  resetRxState();
  return Error::Ok;
}

void StreamMqttTransport::disconnect() noexcept {
  if (stream_ != nullptr) {
    if (connected_ && stream_->isConnected()) {
      const std::uint8_t discFrame[2] = {0xE0U, 0x00U};
      (void)stream_->writeAll(discFrame, sizeof(discFrame));
    }
    stream_->close();
  }
  connected_ = false;
  awaitingConnack_ = false;
  pingOutstanding_ = false;
  pendingDisconnect_ = false;
  resetRxState();
}

Error StreamMqttTransport::publish(std::string_view topic,
                                   const std::uint8_t* payload,
                                   std::size_t len,
                                   std::uint8_t qos,
                                   bool retained,
                                   int* outPacketId) noexcept {
  if (outPacketId != nullptr) {
    *outPacketId = 0;
  }
  if (stream_ == nullptr || !connected_ || !stream_->isConnected()) {
    return Error::NotConnected;
  }
  if (topic.empty() || topic.size() > kMaxTopicBytes || topic.find('\0') != std::string_view::npos) {
    return Error::InvalidTopic;
  }
  if (qos > 1U || (len > 0U && payload == nullptr)) {
    return Error::InvalidArgument;
  }
  if (len > kMaxJsonBytes) {
    return Error::TooLarge;
  }

  const std::uint16_t pid = (qos == 1U) ? allocatePacketId() : 0U;
  const std::size_t remainingLen = 2U + topic.size() + ((qos == 1U) ? 2U : 0U) + len;
  std::uint8_t fixedHdr[5]{};
  fixedHdr[0] = static_cast<std::uint8_t>(0x30U | ((qos & 0x03U) << 1) | (retained ? 0x01U : 0x00U));
  const std::size_t rlBytes = encodeMqttRemainingLength(remainingLen, fixedHdr + 1);

  bool ok = stream_->writeAll(fixedHdr, 1U + rlBytes) && writeMqttUtf8String(*stream_, topic);
  if (ok && qos == 1U) {
    const std::uint8_t pidBe[2] = {
        static_cast<std::uint8_t>((pid >> 8) & 0xFFU),
        static_cast<std::uint8_t>(pid & 0xFFU),
    };
    ok = stream_->writeAll(pidBe, sizeof(pidBe));
  }
  if (ok && len > 0U) {
    ok = stream_->writeAll(payload, len);
  }
  if (!ok) {
    stream_->close();
    connected_ = false;
    awaitingConnack_ = false;
    pendingDisconnect_ = true;
    return Error::TransportFailed;
  }

  lastTxMs_ = stream_->monotonicMs();
  if (outPacketId != nullptr) {
    *outPacketId = static_cast<int>(pid);
  }
  return Error::Ok;
}

Error StreamMqttTransport::subscribe(std::string_view topic,
                                     std::uint8_t qos,
                                     int* outPacketId) noexcept {
  if (outPacketId != nullptr) {
    *outPacketId = 0;
  }
  if (stream_ == nullptr || !connected_ || !stream_->isConnected()) {
    return Error::NotConnected;
  }
  if (topic.empty() || topic.size() > kMaxTopicBytes || topic.find('\0') != std::string_view::npos) {
    return Error::InvalidTopic;
  }
  if (qos > 1U) {
    return Error::InvalidArgument;
  }

  const std::uint16_t pid = allocatePacketId();
  const std::size_t remainingLen = 2U + (2U + topic.size()) + 1U;
  std::uint8_t hdr[7]{};
  hdr[0] = 0x82U;  // SUBSCRIBE with mandatory flags 0010
  const std::size_t rlBytes = encodeMqttRemainingLength(remainingLen, hdr + 1);
  hdr[1U + rlBytes] = static_cast<std::uint8_t>((pid >> 8) & 0xFFU);
  hdr[2U + rlBytes] = static_cast<std::uint8_t>(pid & 0xFFU);

  const bool ok =
      stream_->writeAll(hdr, 3U + rlBytes) &&
      writeMqttUtf8String(*stream_, topic) &&
      stream_->writeAll(&qos, 1U);
  if (!ok) {
    stream_->close();
    connected_ = false;
    awaitingConnack_ = false;
    pendingDisconnect_ = true;
    return Error::TransportFailed;
  }

  lastTxMs_ = stream_->monotonicMs();
  if (outPacketId != nullptr) {
    *outPacketId = static_cast<int>(pid);
  }
  return Error::Ok;
}

Error StreamMqttTransport::unsubscribe(std::string_view topic, int* outPacketId) noexcept {
  if (outPacketId != nullptr) {
    *outPacketId = 0;
  }
  if (stream_ == nullptr || !connected_ || !stream_->isConnected()) {
    return Error::NotConnected;
  }
  if (topic.empty() || topic.size() > kMaxTopicBytes || topic.find('\0') != std::string_view::npos) {
    return Error::InvalidTopic;
  }

  const std::uint16_t pid = allocatePacketId();
  const std::size_t remainingLen = 2U + (2U + topic.size());
  std::uint8_t hdr[7]{};
  hdr[0] = 0xA2U;  // UNSUBSCRIBE with mandatory flags 0010
  const std::size_t rlBytes = encodeMqttRemainingLength(remainingLen, hdr + 1);
  hdr[1U + rlBytes] = static_cast<std::uint8_t>((pid >> 8) & 0xFFU);
  hdr[2U + rlBytes] = static_cast<std::uint8_t>(pid & 0xFFU);

  const bool ok = stream_->writeAll(hdr, 3U + rlBytes) && writeMqttUtf8String(*stream_, topic);
  if (!ok) {
    stream_->close();
    connected_ = false;
    awaitingConnack_ = false;
    pendingDisconnect_ = true;
    return Error::TransportFailed;
  }

  lastTxMs_ = stream_->monotonicMs();
  if (outPacketId != nullptr) {
    *outPacketId = static_cast<int>(pid);
  }
  return Error::Ok;
}

bool StreamMqttTransport::handleCompletePacket(TransportEventCallback cb,
                                               void* ctx,
                                               std::uint64_t nowMs) noexcept {
  const std::uint8_t packetType = static_cast<std::uint8_t>((rxFixedHeader_ >> 4) & 0x0FU);
  const std::uint8_t flags = static_cast<std::uint8_t>(rxFixedHeader_ & 0x0FU);
  const std::size_t remLen = rxRemLen_;

  lastRxMs_ = nowMs;

  if (awaitingConnack_) {
    if (packetType != 2U || flags != 0U || remLen != 2U) {
      failAndEmitDisconnect(cb, ctx);
      return false;
    }
    const std::uint8_t sessionPresent = rxBuf_[0];
    const std::uint8_t returnCode = rxBuf_[1];
    awaitingConnack_ = false;
    if (returnCode == 0U) {
      if ((sessionPresent & 0xFEU) != 0U || (cleanSession_ && sessionPresent != 0U)) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      connected_ = true;
      pingOutstanding_ = false;
      lastTxMs_ = nowMs;
      if (cb != nullptr) {
        TransportEvent ev{};
        ev.type = TransportEventType::Connected;
        cb(ev, ctx);
      }
      return connected_;
    }

    if (returnCode == static_cast<std::uint8_t>(kMqttConnRefuseBadUsername) ||
        returnCode == static_cast<std::uint8_t>(kMqttConnRefuseNotAuthorized)) {
      if (stream_ != nullptr) {
        stream_->close();
      }
      connected_ = false;
      resetRxState();
      if (cb != nullptr) {
        TransportEvent ev{};
        ev.type = TransportEventType::AuthRejected;
        ev.nativeCode = static_cast<int>(returnCode);
        cb(ev, ctx);
      }
      return false;
    }

    failAndEmitDisconnect(cb, ctx, static_cast<int>(returnCode));
    return false;
  }

  switch (packetType) {
    case 3U: {  // PUBLISH
      const std::uint8_t qos = static_cast<std::uint8_t>((flags >> 1) & 0x03U);
      if (qos > 1U || remLen < 2U) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      const std::size_t topicLen =
          (static_cast<std::size_t>(rxBuf_[0]) << 8) | static_cast<std::size_t>(rxBuf_[1]);
      std::size_t offset = 2U + topicLen;
      if (topicLen == 0U || topicLen > kMaxTopicBytes || offset > remLen) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      int packetId = 0;
      if (qos == 1U) {
        if (offset + 2U > remLen) {
          failAndEmitDisconnect(cb, ctx);
          return false;
        }
        const std::uint8_t pidHi = rxBuf_[offset];
        const std::uint8_t pidLo = rxBuf_[offset + 1U];
        packetId = (static_cast<int>(pidHi) << 8) | static_cast<int>(pidLo);
        if (packetId == 0) {
          failAndEmitDisconnect(cb, ctx);
          return false;
        }
        offset += 2U;

        // Immediately send 4-byte PUBACK for inbound QoS 1 PUBLISH.
        const std::uint8_t puback[4] = {0x40U, 0x02U, pidHi, pidLo};
        if (stream_ == nullptr || !stream_->writeAll(puback, sizeof(puback))) {
          failAndEmitDisconnect(cb, ctx);
          return false;
        }
        lastTxMs_ = nowMs;
      }
      const std::size_t payloadLen = remLen - offset;
      if (payloadLen > kMaxJsonBytes) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      if (cb != nullptr) {
        TransportEvent ev{};
        ev.type = TransportEventType::Message;
        ev.packetId = packetId;
        ev.topic = std::string_view(reinterpret_cast<const char*>(rxBuf_ + 2U), topicLen);
        ev.payload = (payloadLen > 0U) ? (rxBuf_ + offset) : nullptr;
        ev.payloadLen = payloadLen;
        cb(ev, ctx);
      }
      return connected_;
    }

    case 4U: {  // PUBACK
      if (flags != 0U || remLen != 2U) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      const int pid = (static_cast<int>(rxBuf_[0]) << 8) | static_cast<int>(rxBuf_[1]);
      if (pid == 0) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      if (cb != nullptr) {
        TransportEvent ev{};
        ev.type = TransportEventType::Published;
        ev.packetId = pid;
        cb(ev, ctx);
      }
      return connected_;
    }

    case 9U: {  // SUBACK
      if (flags != 0U || remLen != 3U) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      const int pid = (static_cast<int>(rxBuf_[0]) << 8) | static_cast<int>(rxBuf_[1]);
      const std::uint8_t granted = rxBuf_[2];
      const bool validGrant =
          (granted == 0x00U || granted == 0x01U || granted == 0x02U || granted == 0x80U);
      if (pid == 0 || !validGrant) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      if (cb != nullptr) {
        TransportEvent ev{};
        ev.type = TransportEventType::Subscribed;
        ev.packetId = pid;
        ev.grantedQos = granted;
        cb(ev, ctx);
      }
      return connected_;
    }

    case 11U: {  // UNSUBACK
      if (flags != 0U || remLen != 2U) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      const int pid = (static_cast<int>(rxBuf_[0]) << 8) | static_cast<int>(rxBuf_[1]);
      if (pid == 0) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      return connected_;
    }

    case 13U: {  // PINGRESP
      if (flags != 0U || remLen != 0U) {
        failAndEmitDisconnect(cb, ctx);
        return false;
      }
      pingOutstanding_ = false;
      return connected_;
    }

    default:
      failAndEmitDisconnect(cb, ctx);
      return false;
  }
}

void StreamMqttTransport::poll(TransportEventCallback cb, void* ctx) noexcept {
  if (pendingDisconnect_) {
    failAndEmitDisconnect(cb, ctx);
    return;
  }
  if (!connected_ && !awaitingConnack_) {
    return;
  }
  if (stream_ == nullptr || !stream_->isConnected()) {
    failAndEmitDisconnect(cb, ctx);
    return;
  }

  const std::uint64_t nowMs = stream_->monotonicMs();

  for (int packetsProcessed = 0; packetsProcessed < 16; ) {
    if (rxState_ == RxState::FixedHeader) {
      std::uint8_t b = 0;
      const std::ptrdiff_t n = stream_->readAvailable(&b, 1U);
      if (n < 0) {
        failAndEmitDisconnect(cb, ctx);
        return;
      }
      if (n == 0) {
        break;
      }
      rxFixedHeader_ = b;
      rxRemLen_ = 0U;
      rxRemLenShift_ = 0U;
      rxRemLenBytes_ = 0U;
      rxPayloadRead_ = 0U;
      rxState_ = RxState::RemainingLength;
    }

    if (rxState_ == RxState::RemainingLength) {
      bool needMore = false;
      while (rxState_ == RxState::RemainingLength) {
        std::uint8_t b = 0;
        const std::ptrdiff_t n = stream_->readAvailable(&b, 1U);
        if (n < 0) {
          failAndEmitDisconnect(cb, ctx);
          return;
        }
        if (n == 0) {
          needMore = true;
          break;
        }
        rxRemLen_ |= static_cast<std::uint32_t>(b & 0x7FU) << rxRemLenShift_;
        ++rxRemLenBytes_;
        rxRemLenShift_ = static_cast<std::uint8_t>(rxRemLenShift_ + 7U);
        if ((b & 0x80U) != 0U) {
          if (rxRemLenBytes_ >= 4U) {
            failAndEmitDisconnect(cb, ctx);
            return;
          }
          continue;
        }
        if (rxRemLen_ > kMaxRxPacketBytes) {
          failAndEmitDisconnect(cb, ctx);
          return;
        }
        rxPayloadRead_ = 0U;
        rxState_ = RxState::Payload;
      }
      if (needMore) {
        break;
      }
    }

    if (rxState_ == RxState::Payload) {
      if (rxPayloadRead_ < rxRemLen_) {
        const std::size_t remaining = static_cast<std::size_t>(rxRemLen_) - rxPayloadRead_;
        const std::ptrdiff_t n = stream_->readAvailable(rxBuf_ + rxPayloadRead_, remaining);
        if (n < 0) {
          failAndEmitDisconnect(cb, ctx);
          return;
        }
        if (n == 0) {
          break;
        }
        rxPayloadRead_ += static_cast<std::size_t>(n);
      }
      if (rxPayloadRead_ == rxRemLen_) {
        rxState_ = RxState::FixedHeader;
        ++packetsProcessed;
        if (!handleCompletePacket(cb, ctx, nowMs)) {
          return;
        }
      }
    }
  }

  // CONNACK timeout watchdog.
  if (awaitingConnack_) {
    if (nowMs >= connectStartedMs_ &&
        (nowMs - connectStartedMs_) >= static_cast<std::uint64_t>(networkTimeoutMs_)) {
      failAndEmitDisconnect(cb, ctx);
    }
    return;
  }

  // Keep-Alive PINGREQ / PINGRESP watchdog.
  if (connected_) {
    if (pingOutstanding_) {
      if (nowMs >= pingSentMs_ &&
          (nowMs - pingSentMs_) >= static_cast<std::uint64_t>(networkTimeoutMs_)) {
        failAndEmitDisconnect(cb, ctx);
      }
    } else if (keepAliveMs_ > 0ULL && nowMs >= lastTxMs_ && (nowMs - lastTxMs_) >= keepAliveMs_) {
      const std::uint8_t pingreq[2] = {0xC0U, 0x00U};
      if (!stream_->writeAll(pingreq, sizeof(pingreq))) {
        failAndEmitDisconnect(cb, ctx);
        return;
      }
      pingOutstanding_ = true;
      pingSentMs_ = nowMs;
      lastTxMs_ = nowMs;
    }
  }
}

#if defined(ARDUINO_ARCH_ESP32)

static_assert(MQTT_CONNECTION_REFUSE_BAD_USERNAME == kMqttConnRefuseBadUsername,
              "ESP-IDF MQTT_CONNECTION_REFUSE_BAD_USERNAME mismatch");
static_assert(MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED == kMqttConnRefuseNotAuthorized,
              "ESP-IDF MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED mismatch");
static_assert(MBEDTLS_ERR_X509_CERT_VERIFY_FAILED == kMbedtlsErrX509CertVerifyFailed ||
                  MBEDTLS_ERR_X509_CERT_VERIFY_FAILED == -kMbedtlsErrX509CertVerifyFailed,
              "mbedTLS MBEDTLS_ERR_X509_CERT_VERIFY_FAILED mismatch");
static_assert(MBEDTLS_ERR_X509_INVALID_FORMAT == kMbedtlsErrX509InvalidFormat ||
                  MBEDTLS_ERR_X509_INVALID_FORMAT == -kMbedtlsErrX509InvalidFormat,
              "mbedTLS MBEDTLS_ERR_X509_INVALID_FORMAT mismatch");

Esp32MqttTransport::~Esp32MqttTransport() noexcept {
  disconnect();
  if (mutex_ != nullptr) {
    vSemaphoreDelete(mutex_);
    mutex_ = nullptr;
  }
}

void Esp32MqttTransport::clearTempCredentials() noexcept {
  secureZero(usernameBuf_, sizeof(usernameBuf_));
  secureZero(passwordBuf_, sizeof(passwordBuf_));
}

void Esp32MqttTransport::clearQueuesLocked() noexcept {
  assembler_.reset();
  queueHead_ = 0;
  queueCount_ = 0;
  for (std::size_t i = 0; i < kMessagePoolSlots; ++i) {
    msgPool_[i].inUse = false;
    msgPool_[i].topicLen = 0;
    msgPool_[i].payloadLen = 0;
    msgPool_[i].topic[0] = '\0';
  }
}

bool Esp32MqttTransport::enqueueLocked(const QueuedEvent& ev) noexcept {
  if (queueCount_ >= kEventQueueSlots) {
    return false;
  }
  const std::size_t tail = (queueHead_ + queueCount_) % kEventQueueSlots;
  eventQueue_[tail] = ev;
  ++queueCount_;
  return true;
}

void Esp32MqttTransport::enqueueTerminalLocked(const QueuedEvent& ev) noexcept {
  if (!enqueueLocked(ev)) {
    clearQueuesLocked();
    (void)enqueueLocked(ev);
  }
}

Error Esp32MqttTransport::connect(const MqttConnectConfig& cfg) noexcept {
  const Error validErr = validateMqttConnectConfig(cfg);
  if (validErr != Error::Ok) {
    return validErr;
  }
  if (mutex_ == nullptr) {
    mutex_ = xSemaphoreCreateMutex();
    if (mutex_ == nullptr) {
      return Error::TransportFailed;
    }
  }

  // Fail-closed TLS check before tearing down or starting a client.
  if (cfg.useTls && cfg.caCertPem == nullptr && !cfg.allowInsecureSkipVerify) {
#if !THINGSLINK_HAS_ESP_CRT_BUNDLE
    return Error::TlsFailed;
#endif
  }

  disconnect();

  const bool isWss = (cfg.transportMode == TransportMode::MqttWss);
  const char* effectiveWsPath =
      (cfg.websocketPath != nullptr && cfg.websocketPath[0] != '\0') ? cfg.websocketPath
                                                                     : kDefaultMqttWssPath;
  const std::size_t wsPathLen = isWss ? std::strlen(effectiveWsPath) : 0U;
  const std::size_t hostLen = std::strlen(cfg.host);
  const std::size_t clientIdLen = std::strlen(cfg.clientId);
  const std::size_t userLen = std::strlen(cfg.username);
  const std::size_t passLen = std::strlen(cfg.password);
  if (hostLen > kMaxHostBytes || clientIdLen > kMaxClientIdBytes ||
      (isWss && wsPathLen > kMaxWebsocketPathBytes) ||
      userLen >= sizeof(usernameBuf_) || passLen >= sizeof(passwordBuf_)) {
    return Error::BufferTooSmall;
  }

  std::memcpy(hostBuf_, cfg.host, hostLen + 1);
  if (isWss) {
    std::memcpy(wsPathBuf_, effectiveWsPath, wsPathLen + 1);
  } else {
    wsPathBuf_[0] = '\0';
  }
  std::memcpy(clientIdBuf_, cfg.clientId, clientIdLen + 1);
  std::memcpy(usernameBuf_, cfg.username, userLen + 1);
  std::memcpy(passwordBuf_, cfg.password, passLen + 1);
  useTls_ = cfg.useTls;

  esp_mqtt_client_config_t idfCfg{};
  constexpr int kBufferSize = static_cast<int>(kMaxJsonBytes + kMaxTopicBytes + 256);

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  idfCfg.broker.address.hostname = hostBuf_;
  idfCfg.broker.address.port = cfg.port;
  if (isWss) {
    idfCfg.broker.address.transport = MQTT_TRANSPORT_OVER_WSS;
    idfCfg.broker.address.path = wsPathBuf_;
  } else {
    idfCfg.broker.address.transport =
        cfg.useTls ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP;
  }
  if (cfg.useTls) {
    if (cfg.caCertPem != nullptr) {
      idfCfg.broker.verification.certificate = cfg.caCertPem;
      idfCfg.broker.verification.skip_cert_common_name_check = cfg.allowInsecureSkipVerify;
    } else if (!cfg.allowInsecureSkipVerify) {
#if THINGSLINK_HAS_ESP_CRT_BUNDLE
      idfCfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
      idfCfg.broker.verification.skip_cert_common_name_check = false;
#else
      clearTempCredentials();
      return Error::TlsFailed;
#endif
    } else {
      idfCfg.broker.verification.skip_cert_common_name_check = true;
    }
  }
  idfCfg.credentials.client_id = clientIdBuf_;
  idfCfg.credentials.username = usernameBuf_;
  idfCfg.credentials.authentication.password = passwordBuf_;
  idfCfg.session.protocol_ver = MQTT_PROTOCOL_V_3_1_1;
  idfCfg.session.keepalive = cfg.keepAliveSec;
  idfCfg.session.disable_clean_session = !cfg.cleanSession;
  idfCfg.network.disable_auto_reconnect = true;
  idfCfg.network.timeout_ms = static_cast<int>(cfg.networkTimeoutMs);
  idfCfg.buffer.size = kBufferSize;
  idfCfg.buffer.out_size = kBufferSize;
#else
  idfCfg.host = hostBuf_;
  idfCfg.port = cfg.port;
  if (isWss) {
    idfCfg.transport = MQTT_TRANSPORT_OVER_WSS;
    idfCfg.path = wsPathBuf_;
  } else {
    idfCfg.transport = cfg.useTls ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP;
  }
  if (cfg.useTls) {
    if (cfg.caCertPem != nullptr) {
      idfCfg.cert_pem = cfg.caCertPem;
    } else if (!cfg.allowInsecureSkipVerify) {
#if THINGSLINK_HAS_ESP_CRT_BUNDLE
      idfCfg.crt_bundle_attach = esp_crt_bundle_attach;
#else
      clearTempCredentials();
      return Error::TlsFailed;
#endif
    }
    idfCfg.skip_cert_common_name_check = cfg.allowInsecureSkipVerify;
  }
  idfCfg.client_id = clientIdBuf_;
  idfCfg.username = usernameBuf_;
  idfCfg.password = passwordBuf_;
  idfCfg.protocol_ver = MQTT_PROTOCOL_V_3_1_1;
  idfCfg.keepalive = cfg.keepAliveSec;
  idfCfg.disable_clean_session = !cfg.cleanSession;
  idfCfg.disable_auto_reconnect = true;
  idfCfg.network_timeout_ms = static_cast<int>(cfg.networkTimeoutMs);
  idfCfg.buffer_size = kBufferSize;
  idfCfg.out_buffer_size = kBufferSize;
#endif

  client_ = esp_mqtt_client_init(&idfCfg);
  clearTempCredentials();
  if (client_ == nullptr) {
    return Error::TransportFailed;
  }

  if (esp_mqtt_client_register_event(client_, MQTT_EVENT_ANY, &Esp32MqttTransport::mqttEventHandler,
                                     this) != ESP_OK ||
      esp_mqtt_client_start(client_) != ESP_OK) {
    disconnect();
    return Error::TransportFailed;
  }
  return Error::Ok;
}

void Esp32MqttTransport::disconnect() noexcept {
  if (client_ != nullptr) {
    esp_mqtt_client_stop(client_);
    esp_mqtt_client_destroy(client_);
    client_ = nullptr;
  }
  if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    connected_ = false;
    clearQueuesLocked();
    xSemaphoreGive(mutex_);
  } else {
    connected_ = false;
    clearQueuesLocked();
  }
  clearTempCredentials();
}

bool Esp32MqttTransport::isConnected() const noexcept {
  if (mutex_ == nullptr) {
    return connected_;
  }
  bool state = false;
  if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
    state = connected_;
    xSemaphoreGive(mutex_);
  }
  return state;
}

Error Esp32MqttTransport::publish(std::string_view topic,
                                  const std::uint8_t* payload,
                                  std::size_t len,
                                  std::uint8_t qos,
                                  bool retained,
                                  int* outPacketId) noexcept {
  if (outPacketId != nullptr) {
    *outPacketId = 0;
  }
  if (client_ == nullptr || !isConnected()) {
    return Error::NotConnected;
  }
  if (topic.empty() || topic.size() > kMaxTopicBytes || topic.find('\0') != std::string_view::npos) {
    return Error::InvalidTopic;
  }
  if (qos > 1U || (len > 0 && payload == nullptr)) {
    return Error::InvalidArgument;
  }
  if (len > kMaxJsonBytes) {
    return Error::TooLarge;
  }
  std::memcpy(txTopicBuf_, topic.data(), topic.size());
  txTopicBuf_[topic.size()] = '\0';

  const char* dataPtr = (len > 0) ? reinterpret_cast<const char*>(payload) : "";
  const int msgId = esp_mqtt_client_publish(client_, txTopicBuf_, dataPtr,
                                            static_cast<int>(len), static_cast<int>(qos),
                                            retained ? 1 : 0);
  if (msgId < 0) {
    return Error::TransportFailed;
  }
  if (outPacketId != nullptr) {
    *outPacketId = msgId;
  }
  return Error::Ok;
}

Error Esp32MqttTransport::subscribe(std::string_view topic,
                                    std::uint8_t qos,
                                    int* outPacketId) noexcept {
  if (outPacketId != nullptr) {
    *outPacketId = 0;
  }
  if (client_ == nullptr || !isConnected()) {
    return Error::NotConnected;
  }
  if (topic.empty() || topic.size() > kMaxTopicBytes || topic.find('\0') != std::string_view::npos) {
    return Error::InvalidTopic;
  }
  if (qos > 1U) {
    return Error::InvalidArgument;
  }
  std::memcpy(txTopicBuf_, topic.data(), topic.size());
  txTopicBuf_[topic.size()] = '\0';

  const int msgId = esp_mqtt_client_subscribe(client_, txTopicBuf_, static_cast<int>(qos));
  if (msgId < 0) {
    return Error::TransportFailed;
  }
  if (outPacketId != nullptr) {
    *outPacketId = msgId;
  }
  return Error::Ok;
}

Error Esp32MqttTransport::unsubscribe(std::string_view topic, int* outPacketId) noexcept {
  if (outPacketId != nullptr) {
    *outPacketId = 0;
  }
  if (client_ == nullptr || !isConnected()) {
    return Error::NotConnected;
  }
  if (topic.empty() || topic.size() > kMaxTopicBytes || topic.find('\0') != std::string_view::npos) {
    return Error::InvalidTopic;
  }
  std::memcpy(txTopicBuf_, topic.data(), topic.size());
  txTopicBuf_[topic.size()] = '\0';

  const int msgId = esp_mqtt_client_unsubscribe(client_, txTopicBuf_);
  if (msgId < 0) {
    return Error::TransportFailed;
  }
  if (outPacketId != nullptr) {
    *outPacketId = msgId;
  }
  return Error::Ok;
}

void Esp32MqttTransport::mqttEventHandler(void* handlerArgs,
                                          esp_event_base_t,
                                          std::int32_t eventId,
                                          void* eventData) noexcept {
  auto* self = static_cast<Esp32MqttTransport*>(handlerArgs);
  auto* event = static_cast<const esp_mqtt_event_t*>(eventData);
  if (self != nullptr && event != nullptr) {
    self->handleMqttEvent(eventId, event);
  }
}

void Esp32MqttTransport::handleMqttEvent(std::int32_t eventId,
                                         const esp_mqtt_event_t* event) noexcept {
  if (mutex_ == nullptr || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
    return;
  }
  if (event->client != client_) {
    xSemaphoreGive(mutex_);
    return;
  }

  switch (eventId) {
    case MQTT_EVENT_CONNECTED: {
      connected_ = true;
      assembler_.reset();
      QueuedEvent ev{};
      ev.type = TransportEventType::Connected;
      enqueueLocked(ev);
      break;
    }

    case MQTT_EVENT_DISCONNECTED: {
      connected_ = false;
      assembler_.reset();
      QueuedEvent ev{};
      ev.type = TransportEventType::Disconnected;
      enqueueTerminalLocked(ev);
      break;
    }

    case MQTT_EVENT_SUBSCRIBED: {
      QueuedEvent ev{};
      ev.type = TransportEventType::Subscribed;
      ev.packetId = event->msg_id;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
      if (event->data != nullptr && event->data_len >= 1) {
        ev.grantedQos = static_cast<std::uint8_t>(event->data[0]);
      } else {
        ev.grantedQos = 0x80U;
      }
#else
      if (event->data != nullptr && event->data_len >= 1) {
        ev.grantedQos = static_cast<std::uint8_t>(event->data[0]);
      } else {
        ev.grantedQos = 1U;
      }
#endif
      enqueueLocked(ev);
      break;
    }

    case MQTT_EVENT_PUBLISHED: {
      QueuedEvent ev{};
      ev.type = TransportEventType::Published;
      ev.packetId = event->msg_id;
      enqueueLocked(ev);
      break;
    }

    case MQTT_EVENT_DATA: {
      if (event->topic_len < 0 || event->data_len < 0 ||
          event->current_data_offset < 0 || event->total_data_len < 0 ||
          (event->topic_len > 0 && event->topic == nullptr) ||
          (event->data_len > 0 && event->data == nullptr)) {
        assembler_.reset();
        break;
      }
      const std::string_view topicView =
          (event->topic_len > 0)
              ? std::string_view(event->topic, static_cast<std::size_t>(event->topic_len))
              : std::string_view{};
      const auto* dataPtr = reinterpret_cast<const std::uint8_t*>(event->data);
      const auto res = assembler_.pushFragment(
          event->msg_id,
          topicView,
          dataPtr,
          static_cast<std::size_t>(event->data_len),
          static_cast<std::size_t>(event->current_data_offset),
          static_cast<std::size_t>(event->total_data_len));
      if (res == MqttFragmentAssembler::Result::Complete) {
        std::int8_t slotIdx = -1;
        for (std::size_t i = 0; i < kMessagePoolSlots; ++i) {
          if (!msgPool_[i].inUse) {
            slotIdx = static_cast<std::int8_t>(i);
            break;
          }
        }
        bool delivered = false;
        if (slotIdx >= 0) {
          MessageBuffer& slot = msgPool_[slotIdx];
          const std::string_view fullTopic = assembler_.topic();
          slot.topicLen = fullTopic.size();
          std::memcpy(slot.topic, fullTopic.data(), slot.topicLen);
          slot.topic[slot.topicLen] = '\0';
          slot.payloadLen = assembler_.payloadLen();
          if (slot.payloadLen > 0) {
            std::memcpy(slot.payload, assembler_.payload(), slot.payloadLen);
          }
          QueuedEvent ev{};
          ev.type = TransportEventType::Message;
          ev.packetId = event->msg_id;
          ev.msgPoolIndex = slotIdx;
          if (enqueueLocked(ev)) {
            slot.inUse = true;
            delivered = true;
          }
        }
        assembler_.reset();
        if (!delivered) {
          // Fail-closed on pool or queue exhaustion so upper layer reconnects for QoS 1 recovery.
          connected_ = false;
          clearQueuesLocked();
          QueuedEvent disc{};
          disc.type = TransportEventType::Disconnected;
          enqueueTerminalLocked(disc);
        }
      }
      break;
    }

    case MQTT_EVENT_ERROR: {
      connected_ = false;
      assembler_.reset();
      EspMqttErrorInfo info{};
      info.useTls = useTls_;
      if (event->error_handle != nullptr) {
        const esp_mqtt_error_codes_t& err = *event->error_handle;
        if (err.error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
          info.errorKind = EspMqttErrorKind::ConnectionRefused;
        } else if (err.error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
          info.errorKind = EspMqttErrorKind::TcpTransport;
        }
        info.connectReturnCode = static_cast<int>(err.connect_return_code);
        info.espTlsLastEspErr = static_cast<int>(err.esp_tls_last_esp_err);
        info.espTlsStackErr = static_cast<int>(err.esp_tls_stack_err);
        info.espTlsCertVerifyFlags = static_cast<int>(err.esp_tls_cert_verify_flags);
        info.espTransportSockErrno = err.esp_transport_sock_errno;
      }
      const ClassifiedTransportError classified = classifyEspMqttError(info);
      QueuedEvent ev{};
      ev.type = classified.eventType;
      ev.nativeCode = classified.nativeCode;
      enqueueTerminalLocked(ev);
      break;
    }

    default:
      break;
  }

  xSemaphoreGive(mutex_);
}

void Esp32MqttTransport::poll(TransportEventCallback cb, void* ctx) noexcept {
  if (mutex_ == nullptr) {
    return;
  }
  for (;;) {
    QueuedEvent queued{};
    bool hasEvent = false;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
      if (queueCount_ > 0) {
        queued = eventQueue_[queueHead_];
        queueHead_ = (queueHead_ + 1U) % kEventQueueSlots;
        --queueCount_;
        hasEvent = true;
        if (queued.msgPoolIndex >= 0 &&
            static_cast<std::size_t>(queued.msgPoolIndex) < kMessagePoolSlots) {
          MessageBuffer& slot = msgPool_[queued.msgPoolIndex];
          dispatchMsg_.topicLen = slot.topicLen;
          std::memcpy(dispatchMsg_.topic, slot.topic, slot.topicLen + 1);
          dispatchMsg_.payloadLen = slot.payloadLen;
          if (slot.payloadLen > 0) {
            std::memcpy(dispatchMsg_.payload, slot.payload, slot.payloadLen);
          }
          slot.inUse = false;
          slot.topicLen = 0;
          slot.payloadLen = 0;
          slot.topic[0] = '\0';
        }
      }
      xSemaphoreGive(mutex_);
    }
    if (!hasEvent) {
      break;
    }
    if (cb == nullptr) {
      continue;
    }
    TransportEvent out{};
    out.type = queued.type;
    out.packetId = queued.packetId;
    out.grantedQos = queued.grantedQos;
    out.nativeCode = queued.nativeCode;
    if (queued.type == TransportEventType::Message) {
      out.topic = std::string_view(dispatchMsg_.topic, dispatchMsg_.topicLen);
      out.payload = dispatchMsg_.payload;
      out.payloadLen = dispatchMsg_.payloadLen;
    }
    cb(out, ctx);
  }
}

#elif defined(ARDUINO_ARCH_ESP8266)

Error Esp8266ByteStream::connect(const char* host,
                                 std::uint16_t port,
                                 bool useTls,
                                 const char* caCertPem,
                                 bool allowInsecureSkipVerify,
                                 std::uint32_t timeoutMs) noexcept {
  if (host == nullptr || host[0] == '\0' || port == 0U) {
    return Error::InvalidArgument;
  }

  close();
  usingTls_ = useTls;

  if (useTls) {
    // Fail-closed: ESP8266 Arduino core ships no global root CA bundle.
    if (caCertPem == nullptr && !allowInsecureSkipVerify) {
      return Error::TlsFailed;
    }
    tlsClient_.setBufferSizes(kBearSslRxBufBytes, kBearSslTxBufBytes);
    tlsClient_.setTimeout(timeoutMs);
    if (caCertPem != nullptr) {
      if (caCertPem[0] == '\0') {
        close();
        return Error::TlsFailed;
      }
      caCert_.~X509List();
      new (&caCert_) BearSSL::X509List(caCertPem);
      if (caCert_.getCount() == 0U) {
        close();
        return Error::TlsFailed;
      }
      tlsClient_.setTrustAnchors(&caCert_);
    } else {
      tlsClient_.setInsecure();
    }
    if (!tlsClient_.connect(host, port)) {
      const int sslErr = tlsClient_.getLastSSLError();
      close();
      return isBearSslCertVerifyError(sslErr) ? Error::TlsFailed : Error::TransportFailed;
    }
  } else {
    plainClient_.setTimeout(timeoutMs);
    if (!plainClient_.connect(host, port)) {
      close();
      return Error::TransportFailed;
    }
  }

  connected_ = true;
  return Error::Ok;
}

void Esp8266ByteStream::close() noexcept {
  tlsClient_.stop();
  plainClient_.stop();
  caCert_.~X509List();
  new (&caCert_) BearSSL::X509List();
  connected_ = false;
}

bool Esp8266ByteStream::isConnected() const noexcept {
  if (!connected_) {
    return false;
  }
  return usingTls_ ? (tlsClient_.connected() != 0U) : (plainClient_.connected() != 0U);
}

bool Esp8266ByteStream::writeAll(const std::uint8_t* data, std::size_t len) noexcept {
  if (!connected_ || (len > 0U && data == nullptr)) {
    return false;
  }
  WiFiClient& client = usingTls_ ? static_cast<WiFiClient&>(tlsClient_) : plainClient_;
  std::size_t sent = 0U;
  while (sent < len) {
    const std::size_t n = client.write(data + sent, len - sent);
    if (n == 0U) {
      return false;
    }
    sent += n;
    yield();
  }
  return true;
}

std::ptrdiff_t Esp8266ByteStream::readAvailable(std::uint8_t* outBuf,
                                                std::size_t maxLen) noexcept {
  if (!connected_ || (maxLen > 0U && outBuf == nullptr)) {
    return -1;
  }
  if (maxLen == 0U) {
    return 0;
  }
  WiFiClient& client = usingTls_ ? static_cast<WiFiClient&>(tlsClient_) : plainClient_;
  const int avail = client.available();
  if (avail > 0) {
    const std::size_t want =
        (static_cast<std::size_t>(avail) < maxLen) ? static_cast<std::size_t>(avail) : maxLen;
    const int got = client.read(outBuf, want);
    if (got < 0) {
      return -1;
    }
    return static_cast<std::ptrdiff_t>(got);
  }
  return (client.connected() != 0U) ? 0 : -1;
}

std::uint64_t Esp8266ByteStream::monotonicMs() noexcept {
  const std::uint32_t cur = static_cast<std::uint32_t>(millis());
  if (cur < lastMillis32_) {
    monotonicBaseMs_ += 0x100000000ULL;
  }
  lastMillis32_ = cur;
  return monotonicBaseMs_ + static_cast<std::uint64_t>(cur);
}

#endif  // defined(ARDUINO_ARCH_ESP32) / defined(ARDUINO_ARCH_ESP8266)

}  // namespace thingslink::esp
