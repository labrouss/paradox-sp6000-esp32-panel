#include "appconfig.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <Preferences.h>

#include "fsutil.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD ""
#endif
#ifndef PANEL_PC_PASSWORD
#define PANEL_PC_PASSWORD "0000"
#endif

SysConfig sysCfg;
AppConfig appCfg;

static const char* APP_PATH = "/cfg/app.json";  // legacy location (migrated into NVS)

// App config is kept in NVS (a separate flash area), so firmware AND web-UI updates both preserve it.
// Packed binary layout, version 1: fixed 24-byte strings keep it ~2.1 KB for a full 32-zone panel.
static const size_t APP_BLOB_SIZE = 1 + MAX_PARTITIONS * 24 + MAX_ZONES * 51 + MAX_PGMS * 27;

static void packStr(uint8_t*& p, const String& s) {
  memset(p, 0, 24);
  strncpy((char*)p, s.c_str(), 24);
  p += 24;
}
static String unpackStr(const uint8_t*& p) {
  char b[25];
  memcpy(b, p, 24);
  b[24] = 0;
  p += 24;
  return String(b);
}

static bool appConfigLoadNvs() {
  Preferences pr;
  pr.begin("appcfg", true);
  size_t len = pr.getBytesLength("blob");
  if (len < APP_BLOB_SIZE) {
    pr.end();
    return false;
  }
  uint8_t buf[APP_BLOB_SIZE];
  pr.getBytes("blob", buf, APP_BLOB_SIZE);
  pr.end();
  const uint8_t* p = buf;
  p++;  // version
  for (int i = 0; i < MAX_PARTITIONS; i++) appCfg.partName[i] = unpackStr(p);
  for (int z = 0; z < MAX_ZONES; z++) {
    ZoneCfg& c = appCfg.zones[z];
    c.name = unpackStr(p);
    c.room = unpackStr(p);
    c.group = *p++;
    c.home = *p++;
    c.policy = *p++;
  }
  for (int i = 0; i < MAX_PGMS; i++) {
    PgmCfg& c = appCfg.pgms[i];
    c.name = unpackStr(p);
    c.pulse = *p++;
    c.pulseSec = *p++;
    c.show = *p++;
  }
  return true;
}

// One-time migration of an old /cfg/app.json left on LittleFS (only present if the UI image wasn't replaced)
static bool migrateFromLittleFS() {
  if (!fsExists(APP_PATH)) return false;
  File f = LittleFS.open(APP_PATH, "r");
  if (!f) return false;
  JsonDocument doc;
  if (deserializeJson(doc, f)) { f.close(); return false; }
  f.close();
  JsonArrayConst parts = doc["partitions"];
  for (int i = 0; i < MAX_PARTITIONS && i < (int)parts.size(); i++) appCfg.partName[i] = parts[i] | "";
  JsonArrayConst zones = doc["zones"];
  for (int i = 0; i < MAX_ZONES && i < (int)zones.size(); i++) {
    JsonObjectConst z = zones[i];
    ZoneCfg& c = appCfg.zones[i];
    c.name = z["name"] | "";
    c.room = z["room"] | "";
    c.group = z["group"] | (int)GROUP_PERIMETER;
    c.home = z["home"] | true;
    c.policy = z["policy"] | (int)POLICY_GROUP_DEFAULT;
  }
  JsonArrayConst pgms = doc["pgms"];
  for (int i = 0; i < MAX_PGMS && i < (int)pgms.size(); i++) {
    JsonObjectConst o = pgms[i];
    PgmCfg& c = appCfg.pgms[i];
    c.name = o["name"] | "";
    c.pulse = o["pulse"] | false;
    c.pulseSec = o["pulseSec"] | 2;
    c.show = o["show"] | false;
  }
  return true;
}

void configBegin() {
  Preferences p;
  p.begin("sys", true);
  sysCfg.ssid = p.getString("ssid", WIFI_SSID);
  sysCfg.wifiPass = p.getString("wpass", WIFI_PASSWORD);
  sysCfg.ssid2 = p.getString("ssid2", "");
  sysCfg.wifiPass2 = p.getString("wpass2", "");
  sysCfg.hostname = p.getString("host", DEFAULT_HOSTNAME);
  sysCfg.pcPassword = p.getString("pcpw", PANEL_PC_PASSWORD);
  sysCfg.panelLoginMode = p.getUChar("loginmode", 0);
  sysCfg.tz = p.getString("tz", DEFAULT_TZ);
  sysCfg.ntp = p.getString("ntp", DEFAULT_NTP);
  sysCfg.mqttEnabled = p.getBool("mqon", false);
  sysCfg.mqttHost = p.getString("mqhost", "");
  sysCfg.mqttPort = p.getUShort("mqport", 1883);
  sysCfg.mqttUser = p.getString("mquser", "");
  sysCfg.mqttPass = p.getString("mqpass", "");
  sysCfg.mqttBase = p.getString("mqbase", DEFAULT_MQTT_BASE);
  sysCfg.syncPanelClock = p.getBool("clksync", true);
  sysCfg.wsBridgeAllowed = p.getBool("bridge", true);
  sysCfg.tgEnabled = p.getBool("tgon", false);
  sysCfg.tgToken = p.getString("tgtok", "");
  sysCfg.tgChat = p.getString("tgchat", "");
  sysCfg.tgPerim = p.getUChar("tgperim", 0);
  sysCfg.tgInterior = p.getUChar("tgint", 0);
  sysCfg.tgArm = p.getBool("tgarm", false);
  sysCfg.tgAlarm = p.getBool("tgalarm", true);
  sysCfg.tgTrouble = p.getBool("tgtrbl", false);
  p.end();

  for (int i = 0; i < MAX_PARTITIONS; i++) appCfg.partName[i] = "";
  if (appConfigLoadNvs()) return;            // permanent store
  if (migrateFromLittleFS()) appConfigSave();  // carry an old file over once
}

void sysConfigSave() {
  Preferences p;
  p.begin("sys", false);
  p.putString("ssid", sysCfg.ssid);
  p.putString("wpass", sysCfg.wifiPass);
  p.putString("ssid2", sysCfg.ssid2);
  p.putString("wpass2", sysCfg.wifiPass2);
  p.putString("host", sysCfg.hostname);
  p.putString("pcpw", sysCfg.pcPassword);
  p.putUChar("loginmode", sysCfg.panelLoginMode);
  p.putString("tz", sysCfg.tz);
  p.putString("ntp", sysCfg.ntp);
  p.putBool("mqon", sysCfg.mqttEnabled);
  p.putString("mqhost", sysCfg.mqttHost);
  p.putUShort("mqport", sysCfg.mqttPort);
  p.putString("mquser", sysCfg.mqttUser);
  p.putString("mqpass", sysCfg.mqttPass);
  p.putString("mqbase", sysCfg.mqttBase);
  p.putBool("clksync", sysCfg.syncPanelClock);
  p.putBool("bridge", sysCfg.wsBridgeAllowed);
  p.putBool("tgon", sysCfg.tgEnabled);
  p.putString("tgtok", sysCfg.tgToken);
  p.putString("tgchat", sysCfg.tgChat);
  p.putUChar("tgperim", sysCfg.tgPerim);
  p.putUChar("tgint", sysCfg.tgInterior);
  p.putBool("tgarm", sysCfg.tgArm);
  p.putBool("tgalarm", sysCfg.tgAlarm);
  p.putBool("tgtrbl", sysCfg.tgTrouble);
  p.end();
}

void appConfigSave() {
  uint8_t buf[APP_BLOB_SIZE];
  uint8_t* p = buf;
  *p++ = 1;  // version
  for (int i = 0; i < MAX_PARTITIONS; i++) packStr(p, appCfg.partName[i]);
  for (int z = 0; z < MAX_ZONES; z++) {
    const ZoneCfg& c = appCfg.zones[z];
    packStr(p, c.name);
    packStr(p, c.room);
    *p++ = c.group;
    *p++ = c.home ? 1 : 0;
    *p++ = c.policy;
  }
  for (int i = 0; i < MAX_PGMS; i++) {
    const PgmCfg& c = appCfg.pgms[i];
    packStr(p, c.name);
    *p++ = c.pulse ? 1 : 0;
    *p++ = c.pulseSec;
    *p++ = c.show ? 1 : 0;
  }
  Preferences pr;
  pr.begin("appcfg", false);
  pr.putBytes("blob", buf, APP_BLOB_SIZE);
  pr.end();
}

uint8_t effectivePolicy(int i) {
  const ZoneCfg& c = appCfg.zones[i];
  if (c.policy != POLICY_GROUP_DEFAULT) return c.policy;
  switch (c.group) {
    case GROUP_INTERIOR: return POLICY_ARMED;
    default: return POLICY_ALWAYS;
  }
}

const char* policyName(uint8_t p) {
  switch (p) {
    case POLICY_ALWAYS: return "always";
    case POLICY_ARMED: return "armed";
    case POLICY_FULL: return "full";
    case POLICY_NEVER: return "never";
    default: return "group";
  }
}

const char* groupName(uint8_t g) {
  switch (g) {
    case GROUP_INTERIOR: return "interior";
    case GROUP_24H: return "24h";
    default: return "perimeter";
  }
}
