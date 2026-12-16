// Paradox SP/MG operator panel for ESP32 (WeMos/LOLIN32 + SSD1306 OLED)
#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <esp_system.h>
#include <time.h>

#include <vector>

#include "appconfig.h"
#include "auth.h"
#include "config.h"
#include "counters.h"
#include "devlog.h"
#include "display.h"
#include "event_table.h"
#include "eventlog.h"
#include "mqtt_push.h"
#include "panel.h"
#include "telegram.h"
#include "web.h"

void bridgeLoop();

// Build and (if the matching toggle is on) queue a Telegram message for an event.
// `armed` is the partition's armed state at the moment, used by the zone filters.
static void maybeTelegram(const LogRec& r, bool armed) {
  bool send = false;
  const char* emoji = "";
  switch (r.cat) {
    case CAT_ALARM: send = sysCfg.tgAlarm; emoji = "\xF0\x9F\x9A\xA8"; break;     // alarm
    case CAT_ARM: send = sysCfg.tgArm; emoji = "\xF0\x9F\x94\x90"; break;         // arm/disarm
    case CAT_TROUBLE: send = sysCfg.tgTrouble; emoji = "\xE2\x9A\xA0\xEF\xB8\x8F"; break;  // trouble
    case CAT_ZONE: {
      if (r.zone < 1 || r.zone > MAX_ZONES) return;
      uint8_t grp = appCfg.zones[r.zone - 1].group;
      uint8_t mode = (grp == GROUP_INTERIOR) ? sysCfg.tgInterior : sysCfg.tgPerim;  // perimeter + 24h share the perimeter setting
      send = (mode == 2) || (mode == 1 && armed);
      emoji = (r.major == 1) ? "\xF0\x9F\x9A\xAA" : "\xE2\x9C\x85";  // door = open, check = closed
      break;
    }
    default: return;
  }
  if (!send) return;
  char tbuf[6] = "--:--";
  if (r.ts) {
    time_t t = r.ts;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(tbuf, sizeof(tbuf), "%H:%M", &tm);
  }
  telegramNotify(String(emoji) + " " + formatEvent(r) + "  (" + tbuf + ")");
}
String apPassword;  // set when running the first-run access point (shown on the OLED)
static WiFiMulti wifiMulti;
static uint8_t g_wifiReason = 0;

// Last Wi-Fi station failure as text (shown on the OLED and in the setup page)
String wifiLastError() {
  switch (g_wifiReason) {
    case 0: return "";
    case 2: case 15: case 204: return "Wrong password (handshake failed)";
    case 201: return "Network not found (2.4 GHz only)";
    case 202: return "Authentication failed";
    case 203: return "Association failed";
    case 205: return "Connection failed";
    case 8: return "Left network";
    default: return "Wi-Fi error " + String(g_wifiReason);
  }
}

static std::vector<px::LiveEvent> pendingEvents;  // filled by the panel callback under AppLock
struct Pulse { uint8_t pgm; uint32_t offAt; };
static std::vector<Pulse> pulses;
static uint32_t rebootAt = 0;
static int32_t lastClockSyncDay = -1;

void requestPgmPulse(uint8_t pgm, uint8_t seconds) {
  AppLock l;
  pulses.push_back({pgm, millis() + seconds * 1000UL});
}

void requestReboot(uint32_t delayMs) {
  AppLock l;
  rebootAt = millis() + delayMs;
  if (rebootAt == 0) rebootAt = 1;
}

String deviceStatusLine() { return String(FW_VERSION) + " " + WiFi.localIP().toString(); }

// Majors whose minor is a zone number (event.py: type="zone")
static bool isZoneEvent(uint8_t major) {
  switch (major) {
    case 0: case 1: case 14: case 17: case 18: case 19: case 20: case 21: case 28: case 35: case 36: case 37: case 38: case 39:
    case 41: case 42: case 43: case 49: case 50: case 51: case 52: case 58: case 59:
      return true;
    default:
      return false;
  }
}

// Housekeeping events that would only add noise (our own software log on/off, bell squawks, PGM status)
static bool isNoise(uint8_t major, uint8_t minor) {
  if (major == 3 || major == 64 || major == 26) return true;
  if (major == 48 && (minor == 2 || minor == 3)) return true;
  if (major == 2 && (minor == 8 || minor == 9 || minor == 10 || minor == 99)) return true;
  if (major == 6 && minor == 1) return true;
  return false;
}

static uint32_t eventTime(const px::LiveEvent& ev) {
  if (clockValid()) return nowEpoch();
  struct tm t = {};
  t.tm_year = ev.year - 1900;
  t.tm_mon = ev.month - 1;
  t.tm_mday = ev.day;
  t.tm_hour = ev.hour;
  t.tm_min = ev.minute;
  t.tm_isdst = -1;
  time_t v = mktime(&t);
  return v > 0 ? (uint32_t)v : 0;
}

static void logTrouble(int byteIndex, int bit, bool active) {
  if (!px::troubleName(byteIndex, bit)) return;  // skip unused bits
  LogRec r{};
  r.ts = nowEpoch();
  r.major = active ? WE_TROUBLE : WE_TROUBLE_RESTORED;
  r.minor = byteIndex * 8 + bit;
  r.cat = CAT_TROUBLE;
  r.level = active ? 30 : 20;
  {
    AppLock l;
    eventLog.append(r);
  }
  webPushEvent(r, true);
  mqttPublishEvent(r, true);
  maybeTelegram(r, false);
}

// Troubles come from the status poll, not from pushed events, so detect changes ourselves
static void checkTroubles() {
  static uint8_t last[5] = {0};
  static bool primed = false;
  AppLock l;
  if (panel.state() != LinkState::Online) return;
  const uint8_t* cur = panel.status().troubles;
  for (int b = 0; b < 5; b++) {
    uint8_t changed = primed ? (cur[b] ^ last[b]) : cur[b];  // first pass: treat active bits as new
    for (int bit = 0; bit < 8; bit++)
      if (changed & (1 << bit)) logTrouble(b, bit, cur[b] & (1 << bit));
    last[b] = cur[b];
  }
  primed = true;
}

static void processEvent(const px::LiveEvent& ev) {
  const EventDef* d = eventLookup(ev.major, ev.minor);
  LogRec r{};
  r.ts = eventTime(ev);
  r.major = ev.major;
  r.minor = ev.minor;
  r.partition = ev.partition;
  r.cat = d ? d->cat : CAT_SYSTEM;
  r.level = d ? d->level : 10;
  memcpy(r.label, ev.label, 16);
  if (isZoneEvent(ev.major) && ev.minor >= 1 && ev.minor <= MAX_ZONES) r.zone = ev.minor;

  bool stored = !isNoise(ev.major, ev.minor);
  bool armedAtEvent = false;
  if ((ev.major == 0 || ev.major == 1) && r.zone) {
    AppLock l;
    int z = r.zone - 1;
    int p = panel.zone(z).partition - 1;
    const auto& st = panel.partition(p).st;
    bool armedAny = st.arm || st.stay || st.sleep || st.entryDelay;
    bool full = (st.arm && !st.stay && !st.sleep) || st.entryDelay;
    uint8_t pol = effectivePolicy(z);
    stored = pol == POLICY_ALWAYS || (pol == POLICY_ARMED && armedAny) || (pol == POLICY_FULL && full);
    armedAtEvent = armedAny;
    if (armedAny) r.flags |= LF_ARMED;
    if (ev.major == 1) counters.count(r.zone, armedAny, (time_t)r.ts);
  }
  if (stored) {
    AppLock l;
    eventLog.append(r);
  }
  if (stored || (ev.major == 0 || ev.major == 1)) webPushEvent(r, stored);
  mqttPublishEvent(r, stored);
  maybeTelegram(r, armedAtEvent);
  if (r.cat == CAT_ALARM && r.level >= 50) displayMessage("ALARM", formatEvent(r).substring(0, 21), 15000);
}

static void startWifi() {
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t info) {
    g_wifiReason = info.wifi_sta_disconnected.reason;
    devlog("Wi-Fi: disconnected, reason %u (%s)\n", g_wifiReason, wifiLastError().c_str());
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) {
    g_wifiReason = 0;
    devlog("Wi-Fi: connected, IP %s, RSSI %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  }, ARDUINO_EVENT_WIFI_STA_GOT_IP);

  WiFi.persistent(false);
  WiFi.setHostname(sysCfg.hostname.c_str());
  if (sysCfg.ssid.length()) {
    int spaces = 0;
    for (unsigned i = 0; i < sysCfg.wifiPass.length(); i++) spaces += sysCfg.wifiPass[i] == ' ';
    devlog("Wi-Fi: connecting to '%s' (password %u chars, %d spaces)%s", sysCfg.ssid.c_str(), (unsigned)sysCfg.wifiPass.length(),
           spaces, sysCfg.ssid2.length() ? (", fallback '" + sysCfg.ssid2 + "'").c_str() : ", no fallback");
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    wifiMulti.addAP(sysCfg.ssid.c_str(), sysCfg.wifiPass.c_str());
    if (sysCfg.ssid2.length()) wifiMulti.addAP(sysCfg.ssid2.c_str(), sysCfg.wifiPass2.c_str());
    uint32_t t0 = millis();
    while (millis() - t0 < 30000) {
      if (wifiMulti.run(8000) == WL_CONNECTED) return;
      delay(200);
    }
    devlog("Wi-Fi: no configured network joined (%s), starting setup access point", wifiLastError().c_str());
  }
  // No (working) Wi-Fi: first-run access point. Credentials are shown on the OLED.
  char pw[9];
  for (int i = 0; i < 8; i++) pw[i] = '0' + esp_random() % 10;
  pw[8] = 0;
  apPassword = pw;
  String ssid = "ParadoxPanel-" + String((uint32_t)ESP.getEfuseMac() & 0xFFFF, HEX);
  WiFi.mode(sysCfg.ssid.length() ? WIFI_AP_STA : WIFI_AP);  // keep retrying the saved network in the background
  WiFi.softAP(ssid.c_str(), pw);
}

void setup() {
  Serial.begin(115200);
  devlogBegin();
  devlog("Boot: firmware %s, reset reason %d", FW_VERSION, (int)esp_reset_reason());
  appLockInit();
  if (!LittleFS.begin(true)) devlog("LittleFS mount failed");
  configBegin();
  displayBegin();
  auth.begin();
  eventLog.begin();
  counters.begin();

  setenv("TZ", sysCfg.tz.c_str(), 1);
  tzset();
  startWifi();
  configTzTime(sysCfg.tz.c_str(), sysCfg.ntp.c_str());

  panel.onEvent([](const px::LiveEvent& ev) {  // runs inside panel.loop() under AppLock
    if (pendingEvents.size() < 32) pendingEvents.push_back(ev);
  });
  panel.begin(&Serial2, sysCfg.panelLoginMode, sysCfg.pcPassword.c_str());

  webBegin();
  mqttBegin();
  telegramBegin();

  LogRec boot{};
  boot.ts = nowEpoch();
  boot.major = WE_BOOT;
  boot.cat = CAT_WEB;
  boot.level = 20;
  strncpy(boot.label, FW_VERSION, sizeof(boot.label));
  {
    AppLock l;
    eventLog.append(boot);
  }
  IPAddress ip = WiFi.status() == WL_CONNECTED ? WiFi.localIP() : WiFi.softAPIP();
  devlog("Paradox panel %s ready, %s://%s%s\n", FW_VERSION, webIsHttps() ? "https" : "http", ip.toString().c_str(),
                apPassword.length() ? (" (setup AP " + WiFi.softAPSSID() + ")").c_str() : "");
}

void loop() {
  panel.loop();

  std::vector<px::LiveEvent> evs;
  {
    AppLock l;
    evs.swap(pendingEvents);
  }
  for (const auto& e : evs) processEvent(e);

  // Output pulses
  {
    AppLock l;
    for (size_t i = 0; i < pulses.size();) {
      if ((int32_t)(millis() - pulses[i].offAt) >= 0) {
        panel.pgm(pulses[i].pgm, px::ACT_PGM_OFF);
        pulses.erase(pulses.begin() + i);
      } else {
        i++;
      }
    }
  }

  // Daily panel clock sync (on first link and then at 03:xx)
  if (sysCfg.syncPanelClock && clockValid()) {
    time_t now = time(nullptr);
    int hour;
    int32_t day = Counters::localDay(now, &hour);
    AppLock l;
    if (panel.state() == LinkState::Online && (lastClockSyncDay < 0 || (day != lastClockSyncDay && hour == 3))) {
      struct tm lt;
      localtime_r(&now, &lt);
      if (panel.setTime(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min)) lastClockSyncDay = day;
    }
  }

  // Wi-Fi reconnect / failover: WiFiMulti reconnects to whichever configured network is in range
  static uint32_t lastWifiCheck = 0;
  if (sysCfg.ssid.length() && WiFi.status() != WL_CONNECTED && millis() - lastWifiCheck > 15000) {
    lastWifiCheck = millis();
    wifiMulti.run(8000);
  }

  // Saved network came back while the setup AP was up: close the AP
  if (apPassword.length() && WiFi.status() == WL_CONNECTED) {
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    apPassword = "";
  }

  checkTroubles();
  bridgeLoop();
  webLoop();
  mqttLoop();
  displayLoop();
  counters.loop();

  if (rebootAt && (int32_t)(millis() - rebootAt) >= 0) {
    devlog("Rebooting");
    displayMessage("Rebooting", "", 5000);
    displayLoop();
    counters.flush();
    delay(200);
    ESP.restart();
  }
  delay(2);
}
