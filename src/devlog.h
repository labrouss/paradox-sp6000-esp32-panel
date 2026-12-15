#pragma once
// Device log: lines go to the USB serial port and to a RAM ring buffer shown in the web UI (Diagnostics › Device log).
// Safe to call from any task. ESP-IDF component logs (Wi-Fi, HTTP server, ...) are captured too.
#include <Arduino.h>

#include <functional>

#define DEVLOG_LINES 120
#define DEVLOG_LINE_LEN 120

struct DevLogLine {
  uint32_t seq;
  uint32_t ms;
  uint32_t ts;  // unix time, 0 if the clock was not set
  char text[DEVLOG_LINE_LEN];
};

void devlogBegin();
void devlog(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// Lines with seq > after, oldest first
void devlogRead(uint32_t after, const std::function<void(const DevLogLine&)>& cb);
uint32_t devlogLastSeq();
void devlogClear();
