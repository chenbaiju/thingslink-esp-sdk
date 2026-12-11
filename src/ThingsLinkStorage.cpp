#include "ThingsLinkStorage.h"

#include "ThingsLinkProtocol.h"

#include <cstring>

#if defined(ARDUINO_ARCH_ESP32)
#include <nvs.h>
#include <nvs_flash.h>
#elif defined(ARDUINO_ARCH_ESP8266)
#include <FS.h>
#include <LittleFS.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define THINGSLINK_STORAGE_NOINLINE __attribute__((noinline))
#else
#define THINGSLINK_STORAGE_NOINLINE
#endif

namespace thingslink::esp {
namespace {

constexpr std::uint8_t kMagic[4] = {'T', 'L', 'C', 'R'};
constexpr std::size_t kHeaderOffset = 0;
constexpr std::size_t kProjectCodeOffset = 12;
constexpr std::size_t kProjectCodeSlotSize = 64;
constexpr std::size_t kDeviceKeyOffset = kProjectCodeOffset + kProjectCodeSlotSize;       // 76
constexpr std::size_t kDeviceKeySlotSize = 64;
constexpr std::size_t kAccessTokenOffset = kDeviceKeyOffset + kDeviceKeySlotSize;         // 140
constexpr std::size_t kAccessTokenSlotSize = kMaxAccessTokenBytes;                        // 64
constexpr std::size_t kProjectKeyOffset = kAccessTokenOffset + kAccessTokenSlotSize;      // 204
constexpr std::size_t kProjectKeySlotSize = kMaxProjectKeyBytes;                          // 113
constexpr std::size_t kTailPadOffset = kProjectKeyOffset + kProjectKeySlotSize;           // 317
constexpr std::size_t kTailPadSize = 3;
constexpr std::size_t kCrcOffset = kTailPadOffset + kTailPadSize;                         // 320

static_assert(kCrcOffset + 4 == kCredentialsBlobBytes, "Credentials BLOB layout mismatch");

std::uint32_t crc32UpdateByte(std::uint32_t crc, std::uint8_t byte) noexcept {
  crc ^= static_cast<std::uint32_t>(byte);
  for (int bit = 0; bit < 8; ++bit) {
    if ((crc & 1U) != 0U) {
      crc = (crc >> 1) ^ 0xEDB88320U;
    } else {
      crc >>= 1;
    }
  }
  return crc;
}

std::uint32_t crc32Update(std::uint32_t crc, const std::uint8_t* data, std::size_t len) noexcept {
  for (std::size_t i = 0; i < len; ++i) {
    crc = crc32UpdateByte(crc, data[i]);
  }
  return crc;
}

std::uint32_t crc32UpdateZeros(std::uint32_t crc, std::size_t count) noexcept {
  for (std::size_t i = 0; i < count; ++i) {
    crc = crc32UpdateByte(crc, 0U);
  }
  return crc;
}

void writeU32Le(std::uint8_t* out, std::uint32_t value) noexcept {
  out[0] = static_cast<std::uint8_t>(value & 0xFFU);
  out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
  out[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
  out[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

std::uint32_t readU32Le(const std::uint8_t* in) noexcept {
  return static_cast<std::uint32_t>(in[0]) |
         (static_cast<std::uint32_t>(in[1]) << 8) |
         (static_cast<std::uint32_t>(in[2]) << 16) |
         (static_cast<std::uint32_t>(in[3]) << 24);
}

std::size_t boundedStrLen(const char* buf, std::size_t cap) noexcept {
  std::size_t len = 0;
  while (len < cap && buf[len] != '\0') {
    ++len;
  }
  return len;
}

Error validateStoredCredentials(const StoredCredentials& creds,
                                std::size_t& outProjLen,
                                std::size_t& outDevLen,
                                std::size_t& outTokLen,
                                std::size_t& outPkLen) noexcept {
  outProjLen = boundedStrLen(creds.projectCode, sizeof(creds.projectCode));
  outDevLen = boundedStrLen(creds.deviceKey, sizeof(creds.deviceKey));
  outTokLen = boundedStrLen(creds.accessToken, sizeof(creds.accessToken));
  outPkLen = boundedStrLen(creds.projectKey, sizeof(creds.projectKey));

  if (outProjLen >= sizeof(creds.projectCode) || outDevLen >= sizeof(creds.deviceKey) ||
      outTokLen >= sizeof(creds.accessToken) || outPkLen >= sizeof(creds.projectKey)) {
    return Error::InvalidCredentials;
  }

  const std::string_view projView(creds.projectCode, outProjLen);
  const std::string_view devView(creds.deviceKey, outDevLen);
  const std::string_view tokView(creds.accessToken, outTokLen);
  const std::string_view pkView(creds.projectKey, outPkLen);

  if (!isValidIdentifier(projView) || !isValidIdentifier(devView)) {
    return Error::InvalidIdentity;
  }
  if (!isValidAccessToken(tokView)) {
    return Error::InvalidCredentials;
  }

  if (creds.authMode == StoredCredentials::kAuthModeV2) {
    char parsedProj[65]{};
    if (parseProjectKey(pkView, parsedProj, sizeof(parsedProj)) != Error::Ok) {
      return Error::InvalidCredentials;
    }
    if (std::string_view(parsedProj) != projView) {
      return Error::InvalidCredentials;
    }
    return Error::Ok;
  }

  if (creds.authMode == StoredCredentials::kAuthModeLegacy) {
    if (outPkLen != 0U) {
      return Error::InvalidCredentials;
    }
    return Error::Ok;
  }

  return Error::InvalidCredentials;
}

bool verifyZeroPaddedSlot(const std::uint8_t* actual,
                          const char* expected,
                          std::size_t expectedLen,
                          std::size_t slotSize,
                          std::uint32_t& runningCrc) noexcept {
  if (expectedLen > slotSize) {
    return false;
  }
  if (expectedLen > 0U && std::memcmp(actual, expected, expectedLen) != 0) {
    return false;
  }
  for (std::size_t i = expectedLen; i < slotSize; ++i) {
    if (actual[i] != 0U) {
      return false;
    }
  }
  if (expectedLen > 0U) {
    runningCrc = crc32Update(runningCrc, reinterpret_cast<const std::uint8_t*>(expected), expectedLen);
  }
  runningCrc = crc32UpdateZeros(runningCrc, slotSize - expectedLen);
  return true;
}

THINGSLINK_STORAGE_NOINLINE Error encodeAndWriteBlob(ICredentialStorage& storage,
                                                     const StoredCredentials& creds) noexcept {
  std::uint8_t writeBuf[kCredentialsBlobBytes]{};
  std::size_t encodedLen = 0;
  const Error encErr = encodeCredentialsBlob(creds, writeBuf, sizeof(writeBuf), encodedLen);
  if (encErr != Error::Ok || encodedLen != kCredentialsBlobBytes) {
    secureZero(writeBuf, sizeof(writeBuf));
    return Error::StorageFailed;
  }
  const Error saveErr = storage.saveBlob(writeBuf, encodedLen);
  secureZero(writeBuf, sizeof(writeBuf));
  return (saveErr == Error::Ok) ? Error::Ok : Error::StorageFailed;
}

THINGSLINK_STORAGE_NOINLINE Error readBackAndVerifyBlob(ICredentialStorage& storage,
                                                        const StoredCredentials& creds) noexcept {
  std::size_t projLen = 0;
  std::size_t devLen = 0;
  std::size_t tokLen = 0;
  std::size_t pkLen = 0;
  if (validateStoredCredentials(creds, projLen, devLen, tokLen, pkLen) != Error::Ok) {
    return Error::StorageFailed;
  }

  std::uint8_t readBuf[kCredentialsBlobBytes]{};
  std::size_t readLen = 0;
  const StorageReadStatus status = storage.loadBlob(readBuf, sizeof(readBuf), readLen);
  if (status != StorageReadStatus::Found || readLen != kCredentialsBlobBytes) {
    secureZero(readBuf, sizeof(readBuf));
    return Error::StorageFailed;
  }

  std::uint8_t expectedHeader[12]{};
  expectedHeader[0] = kMagic[0];
  expectedHeader[1] = kMagic[1];
  expectedHeader[2] = kMagic[2];
  expectedHeader[3] = kMagic[3];
  expectedHeader[4] = kCredentialsBlobVersion;
  expectedHeader[5] = creds.authMode;
  expectedHeader[6] = 0U;
  expectedHeader[7] = 0U;
  expectedHeader[8] = static_cast<std::uint8_t>(projLen);
  expectedHeader[9] = static_cast<std::uint8_t>(devLen);
  expectedHeader[10] = static_cast<std::uint8_t>(tokLen);
  expectedHeader[11] = static_cast<std::uint8_t>(pkLen);

  bool match = (std::memcmp(readBuf + kHeaderOffset, expectedHeader, sizeof(expectedHeader)) == 0);
  std::uint32_t crc = crc32Update(0xFFFFFFFFU, expectedHeader, sizeof(expectedHeader));

  if (match) {
    match = verifyZeroPaddedSlot(readBuf + kProjectCodeOffset, creds.projectCode, projLen,
                                 kProjectCodeSlotSize, crc);
  }
  if (match) {
    match = verifyZeroPaddedSlot(readBuf + kDeviceKeyOffset, creds.deviceKey, devLen,
                                 kDeviceKeySlotSize, crc);
  }
  if (match) {
    match = verifyZeroPaddedSlot(readBuf + kAccessTokenOffset, creds.accessToken, tokLen,
                                 kAccessTokenSlotSize, crc);
  }
  if (match) {
    match = verifyZeroPaddedSlot(readBuf + kProjectKeyOffset, creds.projectKey, pkLen,
                                 kProjectKeySlotSize, crc);
  }
  if (match) {
    const std::uint8_t zeroPad[kTailPadSize]{};
    match = (std::memcmp(readBuf + kTailPadOffset, zeroPad, kTailPadSize) == 0);
    crc = crc32UpdateZeros(crc, kTailPadSize);
  }
  if (match) {
    std::uint8_t expectedCrc[4]{};
    writeU32Le(expectedCrc, crc ^ 0xFFFFFFFFU);
    match = (std::memcmp(readBuf + kCrcOffset, expectedCrc, sizeof(expectedCrc)) == 0);
  }

  secureZero(readBuf, sizeof(readBuf));
  return match ? Error::Ok : Error::StorageFailed;
}

}  // namespace

Error encodeCredentialsBlob(const StoredCredentials& creds,
                            std::uint8_t* outBuf,
                            std::size_t outCap,
                            std::size_t& outLen) noexcept {
  outLen = 0;
  if (outBuf == nullptr || outCap < kCredentialsBlobBytes) {
    return Error::BufferTooSmall;
  }

  std::size_t projLen = 0;
  std::size_t devLen = 0;
  std::size_t tokLen = 0;
  std::size_t pkLen = 0;
  const Error validErr = validateStoredCredentials(creds, projLen, devLen, tokLen, pkLen);
  if (validErr != Error::Ok) {
    return validErr;
  }

  std::memset(outBuf, 0, kCredentialsBlobBytes);
  outBuf[0] = kMagic[0];
  outBuf[1] = kMagic[1];
  outBuf[2] = kMagic[2];
  outBuf[3] = kMagic[3];
  outBuf[4] = kCredentialsBlobVersion;
  outBuf[5] = creds.authMode;
  outBuf[6] = 0U;
  outBuf[7] = 0U;
  outBuf[8] = static_cast<std::uint8_t>(projLen);
  outBuf[9] = static_cast<std::uint8_t>(devLen);
  outBuf[10] = static_cast<std::uint8_t>(tokLen);
  outBuf[11] = static_cast<std::uint8_t>(pkLen);

  std::memcpy(outBuf + kProjectCodeOffset, creds.projectCode, projLen);
  std::memcpy(outBuf + kDeviceKeyOffset, creds.deviceKey, devLen);
  std::memcpy(outBuf + kAccessTokenOffset, creds.accessToken, tokLen);
  if (pkLen > 0U) {
    std::memcpy(outBuf + kProjectKeyOffset, creds.projectKey, pkLen);
  }

  const std::uint32_t crc = crc32Update(0xFFFFFFFFU, outBuf, kCrcOffset) ^ 0xFFFFFFFFU;
  writeU32Le(outBuf + kCrcOffset, crc);
  outLen = kCredentialsBlobBytes;
  return Error::Ok;
}

Error decodeCredentialsBlob(const std::uint8_t* data,
                            std::size_t len,
                            StoredCredentials& outCreds) noexcept {
  outCreds.clear();
  auto fail = [&](Error err) noexcept -> Error {
    outCreds.clear();
    return err;
  };

  if (data == nullptr || len != kCredentialsBlobBytes) {
    return fail(Error::InvalidMessage);
  }
  if (std::memcmp(data, kMagic, sizeof(kMagic)) != 0) {
    return fail(Error::InvalidMessage);
  }
  if (data[4] != kCredentialsBlobVersion || data[6] != 0U || data[7] != 0U) {
    return fail(Error::InvalidVersion);
  }
  for (std::size_t i = 0; i < kTailPadSize; ++i) {
    if (data[kTailPadOffset + i] != 0U) {
      return fail(Error::InvalidMessage);
    }
  }

  const std::uint32_t computedCrc = crc32Update(0xFFFFFFFFU, data, kCrcOffset) ^ 0xFFFFFFFFU;
  const std::uint32_t storedCrc = readU32Le(data + kCrcOffset);
  if (computedCrc != storedCrc) {
    return fail(Error::InvalidMessage);
  }

  const std::uint8_t authMode = data[5];
  const std::size_t projLen = data[8];
  const std::size_t devLen = data[9];
  const std::size_t tokLen = data[10];
  const std::size_t pkLen = data[11];

  if (projLen == 0U || projLen > kProjectCodeSlotSize ||
      devLen == 0U || devLen > kDeviceKeySlotSize ||
      tokLen != kAccessTokenSlotSize ||
      pkLen > kProjectKeySlotSize) {
    return fail(Error::InvalidCredentials);
  }

  auto checkSlotPadding = [](const std::uint8_t* slot, std::size_t usedLen,
                             std::size_t slotSize) noexcept -> bool {
    for (std::size_t i = 0; i < usedLen; ++i) {
      if (slot[i] == 0U) {
        return false;
      }
    }
    for (std::size_t i = usedLen; i < slotSize; ++i) {
      if (slot[i] != 0U) {
        return false;
      }
    }
    return true;
  };

  if (!checkSlotPadding(data + kProjectCodeOffset, projLen, kProjectCodeSlotSize) ||
      !checkSlotPadding(data + kDeviceKeyOffset, devLen, kDeviceKeySlotSize) ||
      !checkSlotPadding(data + kAccessTokenOffset, tokLen, kAccessTokenSlotSize) ||
      !checkSlotPadding(data + kProjectKeyOffset, pkLen, kProjectKeySlotSize)) {
    return fail(Error::InvalidCredentials);
  }

  outCreds.authMode = authMode;
  std::memcpy(outCreds.projectCode, data + kProjectCodeOffset, projLen);
  outCreds.projectCode[projLen] = '\0';
  std::memcpy(outCreds.deviceKey, data + kDeviceKeyOffset, devLen);
  outCreds.deviceKey[devLen] = '\0';
  std::memcpy(outCreds.accessToken, data + kAccessTokenOffset, tokLen);
  outCreds.accessToken[tokLen] = '\0';
  if (pkLen > 0U) {
    std::memcpy(outCreds.projectKey, data + kProjectKeyOffset, pkLen);
  }
  outCreds.projectKey[pkLen] = '\0';

  std::size_t vProj = 0;
  std::size_t vDev = 0;
  std::size_t vTok = 0;
  std::size_t vPk = 0;
  const Error validErr = validateStoredCredentials(outCreds, vProj, vDev, vTok, vPk);
  if (validErr != Error::Ok) {
    return fail(validErr);
  }
  return Error::Ok;
}

// --- CallbackCredentialStorage ---

StorageReadStatus CallbackCredentialStorage::loadBlob(std::uint8_t* outBuf,
                                                      std::size_t outCap,
                                                      std::size_t& outLen) noexcept {
  outLen = 0;
  if (loadFn_ == nullptr) {
    return StorageReadStatus::Error;
  }
  return loadFn_(outBuf, outCap, &outLen, ctx_);
}

Error CallbackCredentialStorage::saveBlob(const std::uint8_t* data, std::size_t len) noexcept {
  if (saveFn_ == nullptr) {
    return Error::StorageFailed;
  }
  return saveFn_(data, len, ctx_);
}

Error CallbackCredentialStorage::clearBlob() noexcept {
  if (clearFn_ == nullptr) {
    return Error::StorageFailed;
  }
  return clearFn_(ctx_);
}

// --- ThingsLinkStorage high-level operations ---

Error ThingsLinkStorage::save(ICredentialStorage& storage,
                              const StoredCredentials& creds) noexcept {
  if (encodeAndWriteBlob(storage, creds) != Error::Ok) {
    return Error::StorageFailed;
  }
  return readBackAndVerifyBlob(storage, creds);
}

StorageReadStatus ThingsLinkStorage::load(ICredentialStorage& storage,
                                          StoredCredentials& outCreds) noexcept {
  outCreds.clear();
  std::uint8_t readBuf[kCredentialsBlobBytes]{};
  std::size_t readLen = 0;
  const StorageReadStatus status = storage.loadBlob(readBuf, sizeof(readBuf), readLen);
  if (status != StorageReadStatus::Found) {
    secureZero(readBuf, sizeof(readBuf));
    return status;
  }
  const Error decErr = decodeCredentialsBlob(readBuf, readLen, outCreds);
  secureZero(readBuf, sizeof(readBuf));
  if (decErr != Error::Ok) {
    outCreds.clear();
    return StorageReadStatus::Error;
  }
  return StorageReadStatus::Found;
}

Error ThingsLinkStorage::clear(ICredentialStorage& storage) noexcept {
  if (storage.clearBlob() != Error::Ok) {
    return Error::StorageFailed;
  }
  std::uint8_t probeBuf[kCredentialsBlobBytes]{};
  std::size_t probeLen = 0;
  const StorageReadStatus status = storage.loadBlob(probeBuf, sizeof(probeBuf), probeLen);
  secureZero(probeBuf, sizeof(probeBuf));
  return (status == StorageReadStatus::NotFound) ? Error::Ok : Error::StorageFailed;
}

// --- ESP32 NVS Storage ---

#if defined(ARDUINO_ARCH_ESP32)

bool Esp32NvsStorage::ensureInitialized() noexcept {
  if (initialized_) {
    return true;
  }
  // Never call nvs_flash_erase() on error; fail closed to protect application NVS data.
  const esp_err_t err = nvs_flash_init();
  if (err != ESP_OK) {
    return false;
  }
  initialized_ = true;
  return true;
}

StorageReadStatus Esp32NvsStorage::loadBlob(std::uint8_t* outBuf,
                                            std::size_t outCap,
                                            std::size_t& outLen) noexcept {
  outLen = 0;
  if (outBuf == nullptr || outCap == 0U || !ensureInitialized()) {
    return StorageReadStatus::Error;
  }
  nvs_handle_t handle = 0;
  const esp_err_t openErr = nvs_open(kNamespace, NVS_READONLY, &handle);
  if (openErr == ESP_ERR_NVS_NOT_FOUND) {
    return StorageReadStatus::NotFound;
  }
  if (openErr != ESP_OK) {
    return StorageReadStatus::Error;
  }
  std::size_t required = 0;
  esp_err_t err = nvs_get_blob(handle, kKey, nullptr, &required);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    nvs_close(handle);
    return StorageReadStatus::NotFound;
  }
  if (err != ESP_OK || required == 0U || required > outCap) {
    nvs_close(handle);
    return StorageReadStatus::Error;
  }
  err = nvs_get_blob(handle, kKey, outBuf, &required);
  nvs_close(handle);
  if (err != ESP_OK) {
    secureZero(outBuf, outCap);
    return StorageReadStatus::Error;
  }
  outLen = required;
  return StorageReadStatus::Found;
}

Error Esp32NvsStorage::saveBlob(const std::uint8_t* data, std::size_t len) noexcept {
  if (data == nullptr || len == 0U || !ensureInitialized()) {
    return Error::StorageFailed;
  }
  nvs_handle_t handle = 0;
  if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) {
    return Error::StorageFailed;
  }
  const esp_err_t setErr = nvs_set_blob(handle, kKey, data, len);
  const esp_err_t commitErr = (setErr == ESP_OK) ? nvs_commit(handle) : setErr;
  nvs_close(handle);
  return (setErr == ESP_OK && commitErr == ESP_OK) ? Error::Ok : Error::StorageFailed;
}

Error Esp32NvsStorage::clearBlob() noexcept {
  if (!ensureInitialized()) {
    return Error::StorageFailed;
  }
  nvs_handle_t handle = 0;
  const esp_err_t openErr = nvs_open(kNamespace, NVS_READWRITE, &handle);
  if (openErr == ESP_ERR_NVS_NOT_FOUND) {
    return Error::Ok;
  }
  if (openErr != ESP_OK) {
    return Error::StorageFailed;
  }
  const esp_err_t eraseErr = nvs_erase_key(handle, kKey);
  if (eraseErr != ESP_OK && eraseErr != ESP_ERR_NVS_NOT_FOUND) {
    nvs_close(handle);
    return Error::StorageFailed;
  }
  const esp_err_t commitErr = nvs_commit(handle);
  nvs_close(handle);
  return (commitErr == ESP_OK) ? Error::Ok : Error::StorageFailed;
}

#elif defined(ARDUINO_ARCH_ESP8266)

bool Esp8266LittleFsStorage::ensureMounted() noexcept {
  if (mounted_) {
    return true;
  }
  // Security/safety red line: NEVER auto-format existing application filesystem on mount error.
  LittleFSConfig cfg;
  cfg.setAutoFormat(false);
  LittleFS.setConfig(cfg);
  if (!LittleFS.begin()) {
    return false;
  }
  mounted_ = true;
  return true;
}

StorageReadStatus Esp8266LittleFsStorage::loadBlob(std::uint8_t* outBuf,
                                                   std::size_t outCap,
                                                   std::size_t& outLen) noexcept {
  outLen = 0;
  if (outBuf == nullptr || outCap == 0U || !ensureMounted()) {
    return StorageReadStatus::Error;
  }
  if (!LittleFS.exists(kPath)) {
    return StorageReadStatus::NotFound;
  }
  File f = LittleFS.open(kPath, "r");
  if (!f) {
    return StorageReadStatus::Error;
  }
  const std::size_t sz = f.size();
  if (sz == 0U || sz > outCap) {
    f.close();
    return StorageReadStatus::Error;
  }
  const std::size_t rd = f.read(outBuf, sz);
  f.close();
  if (rd != sz) {
    secureZero(outBuf, outCap);
    return StorageReadStatus::Error;
  }
  outLen = rd;
  return StorageReadStatus::Found;
}

Error Esp8266LittleFsStorage::saveBlob(const std::uint8_t* data, std::size_t len) noexcept {
  if (data == nullptr || len == 0U || !ensureMounted()) {
    return Error::StorageFailed;
  }
  File wf = LittleFS.open(kTmpPath, "w");
  if (!wf) {
    return Error::StorageFailed;
  }
  const std::size_t written = wf.write(data, len);
  wf.flush();
  wf.close();
  if (written != len) {
    (void)LittleFS.remove(kTmpPath);
    return Error::StorageFailed;
  }

  // Mandatory read-back verification of .new file before atomic rename.
  File rf = LittleFS.open(kTmpPath, "r");
  if (!rf || rf.size() != len) {
    if (rf) {
      rf.close();
    }
    (void)LittleFS.remove(kTmpPath);
    return Error::StorageFailed;
  }
  std::uint8_t chunk[64]{};
  std::size_t verified = 0U;
  bool match = true;
  while (verified < len) {
    const std::size_t want = ((len - verified) < sizeof(chunk)) ? (len - verified) : sizeof(chunk);
    const std::size_t got = rf.read(chunk, want);
    if (got != want || std::memcmp(chunk, data + verified, want) != 0) {
      match = false;
      break;
    }
    verified += want;
  }
  secureZero(chunk, sizeof(chunk));
  rf.close();

  if (!match || !LittleFS.rename(kTmpPath, kPath)) {
    (void)LittleFS.remove(kTmpPath);
    return Error::StorageFailed;
  }
  return Error::Ok;
}

Error Esp8266LittleFsStorage::clearBlob() noexcept {
  if (!ensureMounted()) {
    return Error::StorageFailed;
  }
  bool ok = true;
  if (LittleFS.exists(kTmpPath) && !LittleFS.remove(kTmpPath)) {
    ok = false;
  }
  if (LittleFS.exists(kPath) && !LittleFS.remove(kPath)) {
    ok = false;
  }
  if (!ok || LittleFS.exists(kPath) || LittleFS.exists(kTmpPath)) {
    return Error::StorageFailed;
  }
  return Error::Ok;
}

#endif  // defined(ARDUINO_ARCH_ESP32) / defined(ARDUINO_ARCH_ESP8266)

}  // namespace thingslink::esp
