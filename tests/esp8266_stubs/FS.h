#ifndef THINGSLINK_ESP8266_STUB_FS_H
#define THINGSLINK_ESP8266_STUB_FS_H

#include <cstddef>
#include <cstdint>

namespace fs {

class File {
 public:
  File() noexcept = default;
  explicit operator bool() const noexcept;
  std::size_t size() const noexcept;
  std::size_t read(std::uint8_t* buf, std::size_t size) noexcept;
  std::size_t write(const std::uint8_t* buf, std::size_t size) noexcept;
  void flush() noexcept;
  void close() noexcept;

 private:
  void* impl_{nullptr};
};

class FSConfig {
 public:
  explicit FSConfig(bool autoFormat = true) noexcept : autoFormat_(autoFormat) {}
  FSConfig& setAutoFormat(bool val = true) noexcept {
    autoFormat_ = val;
    return *this;
  }

 protected:
  bool autoFormat_{true};
};

class FS {
 public:
  bool begin() noexcept;
  void end() noexcept;
  bool exists(const char* path) noexcept;
  File open(const char* path, const char* mode) noexcept;
  bool remove(const char* path) noexcept;
  bool rename(const char* pathFrom, const char* pathTo) noexcept;
};

}  // namespace fs

using fs::File;
using fs::FS;
using fs::FSConfig;

#endif  // THINGSLINK_ESP8266_STUB_FS_H
