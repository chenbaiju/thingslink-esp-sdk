#ifndef THINGSLINK_ESP8266_STUB_LITTLEFS_H
#define THINGSLINK_ESP8266_STUB_LITTLEFS_H

#include <FS.h>

class LittleFSConfig : public FSConfig {
 public:
  explicit LittleFSConfig(bool autoFormat = true) noexcept : FSConfig(autoFormat) {}
};

class LittleFSClass : public FS {
 public:
  bool setConfig(const LittleFSConfig& cfg) noexcept;
};

extern LittleFSClass LittleFS;

#endif  // THINGSLINK_ESP8266_STUB_LITTLEFS_H
