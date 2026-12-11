#ifndef THINGSLINK_ESP_SDK_STORAGE_H
#define THINGSLINK_ESP_SDK_STORAGE_H

#include "ThingsLinkConfig.h"

#include <cstddef>
#include <cstdint>

namespace thingslink::esp {

inline constexpr std::uint8_t kCredentialsBlobVersion = 1U;
inline constexpr std::size_t kCredentialsBlobBytes = 324;

enum class StorageReadStatus : std::uint8_t {
  Found = 0,
  NotFound,
  Error
};

// Pure C++17 versioned binary credential BLOB codec with IEEE CRC32 integrity verification.
Error encodeCredentialsBlob(const StoredCredentials& creds,
                            std::uint8_t* outBuf,
                            std::size_t outCap,
                            std::size_t& outLen) noexcept;

Error decodeCredentialsBlob(const std::uint8_t* data,
                            std::size_t len,
                            StoredCredentials& outCreds) noexcept;

class ICredentialStorage {
 public:
  virtual ~ICredentialStorage() noexcept = default;

  virtual StorageReadStatus loadBlob(std::uint8_t* outBuf,
                                     std::size_t outCap,
                                     std::size_t& outLen) noexcept = 0;

  virtual Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept = 0;

  virtual Error clearBlob() noexcept = 0;
};

class CallbackCredentialStorage final : public ICredentialStorage {
 public:
  using LoadFn = StorageReadStatus (*)(std::uint8_t* outBuf,
                                       std::size_t outCap,
                                       std::size_t* outLen,
                                       void* ctx);
  using SaveFn = Error (*)(const std::uint8_t* data, std::size_t len, void* ctx);
  using ClearFn = Error (*)(void* ctx);

  CallbackCredentialStorage() noexcept = default;
  CallbackCredentialStorage(LoadFn loadFn,
                            SaveFn saveFn,
                            ClearFn clearFn,
                            void* ctx = nullptr) noexcept
      : loadFn_(loadFn), saveFn_(saveFn), clearFn_(clearFn), ctx_(ctx) {}

  void setCallbacks(LoadFn loadFn,
                    SaveFn saveFn,
                    ClearFn clearFn,
                    void* ctx = nullptr) noexcept {
    loadFn_ = loadFn;
    saveFn_ = saveFn;
    clearFn_ = clearFn;
    ctx_ = ctx;
  }

  bool isConfigured() const noexcept {
    return loadFn_ != nullptr && saveFn_ != nullptr && clearFn_ != nullptr;
  }

  StorageReadStatus loadBlob(std::uint8_t* outBuf,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept override;

  Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept override;

  Error clearBlob() noexcept override;

 private:
  LoadFn loadFn_{nullptr};
  SaveFn saveFn_{nullptr};
  ClearFn clearFn_{nullptr};
  void* ctx_{nullptr};
};

// High-level atomic credential persistence with mandatory byte-for-byte read-back verification.
class ThingsLinkStorage {
 public:
  static Error save(ICredentialStorage& storage, const StoredCredentials& creds) noexcept;
  static StorageReadStatus load(ICredentialStorage& storage,
                                StoredCredentials& outCreds) noexcept;
  static Error clear(ICredentialStorage& storage) noexcept;
};

#if defined(ARDUINO_ARCH_ESP32)

class Esp32NvsStorage final : public ICredentialStorage {
 public:
  Esp32NvsStorage() noexcept = default;
  ~Esp32NvsStorage() noexcept override = default;

  StorageReadStatus loadBlob(std::uint8_t* outBuf,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept override;

  Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept override;

  Error clearBlob() noexcept override;

 private:
  static constexpr const char* kNamespace = "thingslink";
  static constexpr const char* kKey = "creds";

  bool ensureInitialized() noexcept;

  bool initialized_{false};
};

#elif defined(ARDUINO_ARCH_ESP8266)

class Esp8266LittleFsStorage final : public ICredentialStorage {
 public:
  Esp8266LittleFsStorage() noexcept = default;
  ~Esp8266LittleFsStorage() noexcept override = default;

  StorageReadStatus loadBlob(std::uint8_t* outBuf,
                             std::size_t outCap,
                             std::size_t& outLen) noexcept override;

  Error saveBlob(const std::uint8_t* data, std::size_t len) noexcept override;

  Error clearBlob() noexcept override;

 private:
  static constexpr const char* kPath = "/tl-creds.bin";
  static constexpr const char* kTmpPath = "/tl-creds.new";

  bool ensureMounted() noexcept;

  bool mounted_{false};
};

using Esp8266Storage = Esp8266LittleFsStorage;

#endif

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_STORAGE_H
