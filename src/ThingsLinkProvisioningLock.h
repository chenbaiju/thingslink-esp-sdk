#ifndef THINGSLINK_ESP_SDK_PROVISIONING_LOCK_H
#define THINGSLINK_ESP_SDK_PROVISIONING_LOCK_H

#if defined(ARDUINO_ARCH_ESP8266)
#include <interrupts.h>
#else
#include <atomic>
#endif
#include <cstdint>

namespace thingslink::esp {

enum class ProvisioningTransport : std::uint8_t {
  None = 0,
  SoftAp = 1,
  Ble = 2
};

// Process-wide zero-heap atomic mutex ensuring SoftAP and BLE provisioning never collide.
class ThingsLinkProvisioningLock {
 public:
#if defined(ARDUINO_ARCH_ESP8266)
  // Xtensa LX106 (ESP8266) lacks hardware S32C1I / libatomic CAS; guard the single-core slot
  // with an RAII interrupt-level save/restore critical section.
  static bool tryAcquire(ProvisioningTransport owner) noexcept {
    if (owner == ProvisioningTransport::None) {
      return false;
    }
    esp8266::InterruptLock lock;
    volatile std::uint8_t& slot = ownerSlot();
    if (slot != static_cast<std::uint8_t>(ProvisioningTransport::None)) {
      return false;
    }
    slot = static_cast<std::uint8_t>(owner);
    return true;
  }

  static void release(ProvisioningTransport owner) noexcept {
    if (owner == ProvisioningTransport::None) {
      return;
    }
    esp8266::InterruptLock lock;
    volatile std::uint8_t& slot = ownerSlot();
    if (slot == static_cast<std::uint8_t>(owner)) {
      slot = static_cast<std::uint8_t>(ProvisioningTransport::None);
    }
  }

  static ProvisioningTransport currentOwner() noexcept {
    esp8266::InterruptLock lock;
    return static_cast<ProvisioningTransport>(ownerSlot());
  }

 private:
  static volatile std::uint8_t& ownerSlot() noexcept {
    static volatile std::uint8_t current{
        static_cast<std::uint8_t>(ProvisioningTransport::None)};
    return current;
  }
#else
  static bool tryAcquire(ProvisioningTransport owner) noexcept {
    if (owner == ProvisioningTransport::None) {
      return false;
    }
    std::uint8_t expected = static_cast<std::uint8_t>(ProvisioningTransport::None);
    return ownerSlot().compare_exchange_strong(
        expected,
        static_cast<std::uint8_t>(owner),
        std::memory_order_acq_rel,
        std::memory_order_acquire);
  }

  static void release(ProvisioningTransport owner) noexcept {
    if (owner == ProvisioningTransport::None) {
      return;
    }
    std::uint8_t expected = static_cast<std::uint8_t>(owner);
    (void)ownerSlot().compare_exchange_strong(
        expected,
        static_cast<std::uint8_t>(ProvisioningTransport::None),
        std::memory_order_acq_rel,
        std::memory_order_acquire);
  }

  static ProvisioningTransport currentOwner() noexcept {
    return static_cast<ProvisioningTransport>(ownerSlot().load(std::memory_order_acquire));
  }

 private:
  static std::atomic<std::uint8_t>& ownerSlot() noexcept {
    static std::atomic<std::uint8_t> current{
        static_cast<std::uint8_t>(ProvisioningTransport::None)};
    return current;
  }
#endif
};

}  // namespace thingslink::esp

#endif  // THINGSLINK_ESP_SDK_PROVISIONING_LOCK_H
