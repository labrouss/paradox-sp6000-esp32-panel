#include "eventlog.h"

#include <LittleFS.h>

#include "fsutil.h"

#include "appconfig.h"
#include "event_table.h"
#include "protocol.h"

EventLog eventLog;
static const char* LOG_PATH = "/log/events.bin";
static constexpr uint32_t MAGIC = 0x50584C31;  // "PXL1"

bool EventLog::begin() {
  LittleFS.mkdir("/log");
  File f = fsExists(LOG_PATH) ? LittleFS.open(LOG_PATH, "r") : File();
  if (f && f.read((uint8_t*)&hdr_, sizeof(hdr_)) == sizeof(hdr_) && hdr_.magic == MAGIC && hdr_.head < EVENT_LOG_CAPACITY &&
      hdr_.count <= EVENT_LOG_CAPACITY) {
    f.close();
    return true;
  }
  if (f) f.close();
  hdr_ = {MAGIC, 0, 0, 0};
  File w = LittleFS.open(LOG_PATH, "w");
  if (!w) return false;
  w.write((uint8_t*)&hdr_, sizeof(hdr_));
  w.close();
  return true;
}

bool EventLog::writeHdr() {
  File f = LittleFS.open(LOG_PATH, "r+");
  if (!f) return false;
  f.seek(0);
  f.write((uint8_t*)&hdr_, sizeof(hdr_));
  f.close();
  return true;
}

void EventLog::append(LogRec& r) {
  r.seq = ++hdr_.seq;
  File f = LittleFS.open(LOG_PATH, "r+");
  if (!f) return;
  f.seek(16 + hdr_.head * sizeof(LogRec));
  f.write((uint8_t*)&r, sizeof(r));
  hdr_.head = (hdr_.head + 1) % EVENT_LOG_CAPACITY;
  if (hdr_.count < EVENT_LOG_CAPACITY) hdr_.count++;
  f.seek(0);
  f.write((uint8_t*)&hdr_, sizeof(hdr_));
  f.close();
}

int EventLog::query(int cat, uint32_t beforeSeq, int limit, const std::function<void(const LogRec&)>& cb) {
  File f = LittleFS.open(LOG_PATH, "r");
  if (!f) return 0;
  int delivered = 0;
  LogRec r;
  for (uint32_t i = 0; i < hdr_.count && delivered < limit; i++) {
    uint32_t slot = (hdr_.head + EVENT_LOG_CAPACITY - 1 - i) % EVENT_LOG_CAPACITY;
    f.seek(16 + slot * sizeof(LogRec));
    if (f.read((uint8_t*)&r, sizeof(r)) != sizeof(r)) break;
    if (beforeSeq && r.seq >= beforeSeq) continue;
    if (cat >= 0 && r.cat != cat) continue;
    cb(r);
    delivered++;
  }
  f.close();
  return delivered;
}

static String labelOf(const LogRec& r) {
  char buf[17];
  memcpy(buf, r.label, 16);
  buf[16] = 0;
  String s(buf);
  s.trim();
  if (r.zone >= 1 && r.zone <= MAX_ZONES && appCfg.zones[r.zone - 1].name.length()) return appCfg.zones[r.zone - 1].name;
  return s;
}

String formatEvent(const LogRec& r) {
  String label = labelOf(r);
  if (r.major >= 200) {
    if (r.major == WE_TROUBLE || r.major == WE_TROUBLE_RESTORED) {
      const char* n = px::troubleName(r.minor / 8, r.minor % 8);
      String s(n ? n : "Trouble");
      return r.major == WE_TROUBLE_RESTORED ? s + " restored" : s;
    }
    switch (r.major) {
      case WE_LOGIN: return "Signed in: " + label;
      case WE_LOGIN_FAIL: return "Failed sign-in: " + label;
      case WE_LOCKOUT: return "Sign-in locked: " + label;
      case WE_OTA: return "Firmware updated by " + label;
      case WE_REBOOT: return "Reboot requested by " + label;
      case WE_CONFIG: return "Settings changed by " + label;
      case WE_RELEASE: return "Serial port released by " + label;
      case WE_BOOT: return "Bridge started";
      case WE_COMMAND: {
        static const char* names[] = {"?", "Stay arm", "Force arm", "Sleep arm", "Full arm", "Disarm"};
        const char* what = r.minor <= 5 ? names[r.minor]
                           : r.minor == 0x10 ? "Bypass toggle"
                           : r.minor == 0x1B ? "Clear alarm memory"
                           : (r.minor >= 0x30 && r.minor <= 0x33) ? "Output command" : "Command";
        return String(what) + " requested by " + label;
      }
    }
  }
  const EventDef* d = eventLookup(r.major, r.minor);
  if (!d) return "Event " + String(r.major) + "/" + String(r.minor) + " " + label;
  String m(d->msg);
  m.replace("{label}", label);
  return m;
}
