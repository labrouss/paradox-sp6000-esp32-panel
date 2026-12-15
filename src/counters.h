#pragma once
#include <Arduino.h>
#include <time.h>

#include "config.h"

// Per-zone trigger counters, independent of the logging policy.
// Hourly ring (48 h) and daily ring (366 days), persisted to LittleFS.
enum StatPeriod : uint8_t { SP_DAY = 0, SP_WEEK = 1, SP_MONTH = 2, SP_YEAR = 3 };

class Counters {
 public:
  void begin();
  void count(int zone, bool armed, time_t t);  // zone 1-based
  void loop();                                 // persists when due
  void flush();
  // zone 0 = all zones. Fills up to 30 buckets (24 / 7 / 30 / 12). Returns bucket count.
  int series(StatPeriod p, int zone, uint32_t* out, time_t now);
  uint32_t total(StatPeriod p, int zone, time_t now);
  uint32_t armedTotal(StatPeriod p, time_t now);
  static int32_t localDay(time_t t, int* hour = nullptr);
  static void civilFromDays(int32_t z, int* y, int* m, int* d);

 private:
  struct Data {
    uint32_t magic;
    int32_t hourTag[48];
    uint16_t hourly[48][MAX_ZONES];
    int32_t dayTag[366];
    uint16_t daily[366][MAX_ZONES];
    uint16_t armedDaily[366];
  };
  Data* d_ = nullptr;
  bool dirty_ = false;
  uint32_t lastFlushMs_ = 0;
  int hourSlot(int32_t absHour, bool create);
  int daySlot(int32_t day, bool create);
};

extern Counters counters;
