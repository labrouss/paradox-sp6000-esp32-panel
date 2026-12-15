#pragma once
#include <sys/stat.h>
#include <Arduino.h>
// File check that does not log "does not exist" errors (LittleFS mounts at /littlefs)
inline bool fsExists(const String& path) {
  struct stat st;
  return stat(("/littlefs" + path).c_str(), &st) == 0;
}
