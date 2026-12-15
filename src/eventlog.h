#pragma once
#include <Arduino.h>

#include <functional>

#include "config.h"

// Fixed-size 32-byte records in a ring file on LittleFS.
struct LogRec {
  uint32_t ts;        // unix time (0 if the clock was not set)
  uint32_t seq;       // monotonically increasing id
  uint8_t major, minor, partition, cat;
  uint8_t level, flags, zone, user;  // zone: 1-based or 0
  char label[16];     // not NUL-terminated when 16 chars long
};
static_assert(sizeof(LogRec) == 32, "LogRec must be 32 bytes");

enum LogFlags : uint8_t { LF_WEB = 0x01, LF_ARMED = 0x02 };

// Web-originated events use majors >= 200 (not used by SP/MG panels)
enum WebEvent : uint8_t {
  WE_LOGIN = 200, WE_LOGIN_FAIL = 201, WE_COMMAND = 202, WE_OTA = 203, WE_REBOOT = 204, WE_CONFIG = 205,
  WE_RELEASE = 206, WE_LOCKOUT = 207, WE_BOOT = 208,
  WE_TROUBLE = 210, WE_TROUBLE_RESTORED = 211,  // minor = troubleByte*8 + bit
};

class EventLog {
 public:
  bool begin();
  void append(LogRec& r);  // assigns seq
  // Newest first; returns number delivered. cat < 0 = all. beforeSeq = 0 = from newest.
  int query(int cat, uint32_t beforeSeq, int limit, const std::function<void(const LogRec&)>& cb);
  uint32_t count() const { return hdr_.count; }
  uint32_t lastSeq() const { return hdr_.seq; }
  size_t bytesUsed() const { return 16 + (size_t)hdr_.count * sizeof(LogRec); }

 private:
  struct Hdr { uint32_t magic, head, count, seq; } hdr_{};
  bool writeHdr();
};

extern EventLog eventLog;

// Human readable text for a record ("Zone Front door open")
String formatEvent(const LogRec& r);
