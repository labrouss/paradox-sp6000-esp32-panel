#include "devlog.h"

#include <esp_log.h>
#include <memory>
#include <stdarg.h>
#include <time.h>

static DevLogLine* ring = nullptr;
static uint32_t head = 0, count = 0, seqNo = 0;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t origVprintf = nullptr;

static void store(const char* text) {
  if (!ring) return;
  // strip trailing newline / ANSI colour codes from IDF logs
  char clean[DEVLOG_LINE_LEN];
  size_t n = 0;
  for (const char* p = text; *p && n < sizeof(clean) - 1; p++) {
    if (*p == '\x1b') {  // skip "\x1b[0;31m" style sequences
      while (*p && *p != 'm') p++;
      if (!*p) break;
      continue;
    }
    if (*p == '\n' || *p == '\r') continue;
    clean[n++] = *p;
  }
  clean[n] = 0;
  if (!n) return;
  uint32_t ts = time(nullptr) > 1700000000 ? (uint32_t)time(nullptr) : 0;
  portENTER_CRITICAL(&mux);
  DevLogLine& l = ring[head];
  l.seq = ++seqNo;
  l.ms = millis();
  l.ts = ts;
  memcpy(l.text, clean, n + 1);
  head = (head + 1) % DEVLOG_LINES;
  if (count < DEVLOG_LINES) count++;
  portEXIT_CRITICAL(&mux);
}

static int idfHook(const char* fmt, va_list args) {
  char buf[DEVLOG_LINE_LEN];
  va_list copy;
  va_copy(copy, args);
  vsnprintf(buf, sizeof(buf), fmt, copy);
  va_end(copy);
  store(buf);
  return origVprintf ? origVprintf(fmt, args) : vprintf(fmt, args);
}

void devlogBegin() {
  if (ring) return;
  ring = (DevLogLine*)calloc(DEVLOG_LINES, sizeof(DevLogLine));
  origVprintf = esp_log_set_vprintf(idfHook);
}

void devlog(const char* fmt, ...) {
  char buf[DEVLOG_LINE_LEN];
  va_list a;
  va_start(a, fmt);
  vsnprintf(buf, sizeof(buf), fmt, a);
  va_end(a);
  Serial.println(buf);
  store(buf);
}

void devlogRead(uint32_t after, const std::function<void(const DevLogLine&)>& cb) {
  if (!ring) return;
  // copy out under the lock, call back outside it
  std::unique_ptr<DevLogLine[]> snap(new DevLogLine[DEVLOG_LINES]);
  uint32_t n = 0;
  portENTER_CRITICAL(&mux);
  for (uint32_t i = 0; i < count; i++) {
    const DevLogLine& l = ring[(head + DEVLOG_LINES - count + i) % DEVLOG_LINES];
    if (l.seq > after) snap[n++] = l;
  }
  portEXIT_CRITICAL(&mux);
  for (uint32_t i = 0; i < n; i++) cb(snap[i]);
}

uint32_t devlogLastSeq() { return seqNo; }

void devlogClear() {
  portENTER_CRITICAL(&mux);
  count = 0;
  portEXIT_CRITICAL(&mux);
  devlog("Log cleared");
}
