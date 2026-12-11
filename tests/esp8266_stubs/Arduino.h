#ifndef THINGSLINK_ESP8266_STUB_ARDUINO_H
#define THINGSLINK_ESP8266_STUB_ARDUINO_H

#include <cstddef>
#include <cstdint>
#include <cstring>

#ifndef HIGH
#define HIGH 0x1
#endif
#ifndef LOW
#define LOW 0x0
#endif
#ifndef INPUT
#define INPUT 0x00
#endif
#ifndef OUTPUT
#define OUTPUT 0x01
#endif
#ifndef INPUT_PULLUP
#define INPUT_PULLUP 0x02
#endif
#ifndef PROGMEM
#define PROGMEM
#endif

using byte = std::uint8_t;

class String {
 public:
  String() noexcept = default;
  String(const char* s) noexcept : ptr_(s != nullptr ? s : ""), len_(s != nullptr ? std::strlen(s) : 0U) {}
  String(const char* s, std::size_t n) noexcept : ptr_(s != nullptr ? s : ""), len_(s != nullptr ? n : 0U) {}
  String(const String& other) noexcept = default;
  String& operator=(const String& other) noexcept = default;

  const char* c_str() const noexcept { return ptr_; }
  std::size_t length() const noexcept { return len_; }
  bool isEmpty() const noexcept { return len_ == 0U; }

 private:
  const char* ptr_{""};
  std::size_t len_{0U};
};

class EspClass {
 public:
  std::uint32_t getChipId() const noexcept;
  std::uint32_t random() const noexcept;
  std::uint8_t getCpuFreqMHz() const noexcept;
  std::uint32_t getFlashChipRealSize() const noexcept;
  std::uint32_t getFreeHeap() const noexcept;
  std::uint32_t getSketchSize() const noexcept;
  std::uint32_t getFreeSketchSpace() const noexcept;
  String getFullVersion() const noexcept;
  void restart() noexcept;
};

extern EspClass ESP;

class HardwareSerial {
 public:
  void begin(unsigned long baud) noexcept;
  int available() noexcept;
  int read() noexcept;
  std::size_t print(const char* s) noexcept;
  std::size_t print(const String& s) noexcept;
  std::size_t print(int v) noexcept;
  std::size_t print(unsigned int v) noexcept;
  std::size_t print(long v) noexcept;
  std::size_t print(unsigned long v) noexcept;
  std::size_t println() noexcept;
  std::size_t println(const char* s) noexcept;
  std::size_t println(const String& s) noexcept;
  std::size_t println(int v) noexcept;
  std::size_t println(unsigned int v) noexcept;
  std::size_t println(long v) noexcept;
  std::size_t println(unsigned long v) noexcept;
  std::size_t write(const std::uint8_t* buf, std::size_t len) noexcept;

#if defined(__GNUC__) || defined(__clang__)
  __attribute__((format(printf, 2, 3)))
#endif
  int printf(const char* fmt, ...) noexcept;
};

extern HardwareSerial Serial;

unsigned long millis(void) noexcept;
unsigned long micros(void) noexcept;
void delay(unsigned long ms) noexcept;
void yield(void) noexcept;
void pinMode(std::uint8_t pin, std::uint8_t mode) noexcept;
void digitalWrite(std::uint8_t pin, std::uint8_t val) noexcept;
int digitalRead(std::uint8_t pin) noexcept;

#endif  // THINGSLINK_ESP8266_STUB_ARDUINO_H
