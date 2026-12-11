#ifndef THINGSLINK_ESP8266_STUB_INTERRUPTS_H
#define THINGSLINK_ESP8266_STUB_INTERRUPTS_H

#include <Arduino.h>
#include <cstdint>

namespace esp8266 {

class InterruptLock {
 public:
  InterruptLock() noexcept;
  ~InterruptLock() noexcept;
  std::uint32_t savedInterruptLevel() const noexcept;

 protected:
  std::uint32_t _state{0U};
};

}  // namespace esp8266

#endif  // THINGSLINK_ESP8266_STUB_INTERRUPTS_H
