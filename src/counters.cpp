#include "counters.h"

#include <LittleFS.h>

#include "fsutil.h"

Counters counters;
static const char* PATH = "/stats/counters.bin";
static constexpr uint32_t MAGIC = 0x50584333;  // "PXC3"

// days_from_civil / civil_from_days (H. Hinnant)
static int32_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int32_t)doe - 719468;
}

void Counters::civilFromDays(int32_t z, int* y, int* m, int* d) {
  z += 719468;
  const int32_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int yy = (int)yoe + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  *d = (int)(doy - (153 * mp + 2) / 5 + 1);
  *m = (int)(mp < 10 ? mp + 3 : mp - 9);
  *y = yy + (*m <= 2);
}

int32_t Counters::localDay(time_t t, int* hour) {
  struct tm lt;
  localtime_r(&t, &lt);
  if (hour) *hour = lt.tm_hour;
  return daysFromCivil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
}

void Counters::begin() {
  d_ = (Data*)calloc(1, sizeof(Data));
  if (!d_) return;
  File f = fsExists(PATH) ? LittleFS.open(PATH, "r") : File();
  if (f && f.size() == sizeof(Data)) {
    f.read((uint8_t*)d_, sizeof(Data));
    if (d_->magic != MAGIC) memset(d_, 0, sizeof(Data));
  }
  if (f) f.close();
  if (d_->magic != MAGIC) {
    d_->magic = MAGIC;
    for (auto& t : d_->hourTag) t = -1;
    for (auto& t : d_->dayTag) t = -1;
  }
}

int Counters::hourSlot(int32_t absHour, bool create) {
  int s = ((absHour % 48) + 48) % 48;
  if (d_->hourTag[s] != absHour) {
    if (!create) return -1;
    d_->hourTag[s] = absHour;
    memset(d_->hourly[s], 0, sizeof(d_->hourly[s]));
  }
  return s;
}

int Counters::daySlot(int32_t day, bool create) {
  int s = ((day % 366) + 366) % 366;
  if (d_->dayTag[s] != day) {
    if (!create) return -1;
    d_->dayTag[s] = day;
    memset(d_->daily[s], 0, sizeof(d_->daily[s]));
    d_->armedDaily[s] = 0;
  }
  return s;
}

void Counters::count(int zone, bool armed, time_t t) {
  if (!d_ || zone < 1 || zone > MAX_ZONES || t < 1700000000) return;  // need a valid clock
  int hour;
  int32_t day = localDay(t, &hour);
  int hs = hourSlot(day * 24 + hour, true);
  int ds = daySlot(day, true);
  if (d_->hourly[hs][zone - 1] < 0xFFFF) d_->hourly[hs][zone - 1]++;
  if (d_->daily[ds][zone - 1] < 0xFFFF) d_->daily[ds][zone - 1]++;
  if (armed && d_->armedDaily[ds] < 0xFFFF) d_->armedDaily[ds]++;
  dirty_ = true;
}

void Counters::loop() {
  if (dirty_ && millis() - lastFlushMs_ > 10UL * 60 * 1000) flush();
}

void Counters::flush() {
  if (!d_ || !dirty_) return;
  LittleFS.mkdir("/stats");
  File f = LittleFS.open("/stats/counters.tmp", "w");
  if (!f) return;
  f.write((uint8_t*)d_, sizeof(Data));
  f.close();
  LittleFS.remove(PATH);
  LittleFS.rename("/stats/counters.tmp", PATH);
  dirty_ = false;
  lastFlushMs_ = millis();
}

static uint32_t sumZones(const uint16_t* row, int zone) {
  if (zone >= 1) return row[zone - 1];
  uint32_t s = 0;
  for (int i = 0; i < MAX_ZONES; i++) s += row[i];
  return s;
}

int Counters::series(StatPeriod p, int zone, uint32_t* out, time_t now) {
  if (!d_) return 0;
  int hourNow;
  int32_t today = localDay(now, &hourNow);
  if (p == SP_DAY) {
    for (int h = 0; h < 24; h++) {
      int s = hourSlot(today * 24 + h, false);
      out[h] = s < 0 ? 0 : sumZones(d_->hourly[s], zone);
    }
    return 24;
  }
  if (p == SP_WEEK || p == SP_MONTH) {
    int n = p == SP_WEEK ? 7 : 30;
    for (int i = 0; i < n; i++) {
      int s = daySlot(today - (n - 1 - i), false);
      out[i] = s < 0 ? 0 : sumZones(d_->daily[s], zone);
    }
    return n;
  }
  // SP_YEAR: 12 calendar months ending with the current month
  int y, m, dd;
  civilFromDays(today, &y, &m, &dd);
  for (int i = 0; i < 12; i++) out[i] = 0;
  for (int s = 0; s < 366; s++) {
    int32_t day = d_->dayTag[s];
    if (day < 0 || day > today) continue;
    int yy, mm, d2;
    civilFromDays(day, &yy, &mm, &d2);
    int back = (y - yy) * 12 + (m - mm);
    if (back >= 0 && back < 12) out[11 - back] += sumZones(d_->daily[s], zone);
  }
  return 12;
}

uint32_t Counters::total(StatPeriod p, int zone, time_t now) {
  uint32_t buf[30];
  int n = series(p, zone, buf, now);
  uint32_t s = 0;
  for (int i = 0; i < n; i++) s += buf[i];
  return s;
}

uint32_t Counters::armedTotal(StatPeriod p, time_t now) {
  if (!d_) return 0;
  int32_t today = localDay(now);
  int n = p == SP_DAY ? 1 : p == SP_WEEK ? 7 : p == SP_MONTH ? 30 : 366;
  uint32_t s = 0;
  for (int i = 0; i < n; i++) {
    int slot = daySlot(today - i, false);
    if (slot >= 0) s += d_->armedDaily[slot];
  }
  return s;
}
