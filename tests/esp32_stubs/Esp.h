#ifndef THINGSLINK_ESP32_STUB_ESP_H
#define THINGSLINK_ESP32_STUB_ESP_H

#include <cstdint>

class EspClass {
 public:
  const char* getChipModel() const noexcept;
  const char* getSdkVersion() const noexcept;
  std::uint32_t getCpuFreqMHz() const noexcept;
  std::uint32_t getFlashChipSize() const noexcept;
  std::uint32_t getPsramSize() const noexcept;
  std::uint32_t getFreeHeap() const noexcept;
  std::uint32_t getSketchSize() const noexcept;
  std::uint32_t getFreeSketchSpace() const noexcept;
  void restart() noexcept;
};

extern EspClass ESP;

#endif  // THINGSLINK_ESP32_STUB_ESP_H
