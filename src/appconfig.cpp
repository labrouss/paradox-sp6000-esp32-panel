#include "appconfig.h"

#include <ArduinoJson.h>
#include <LittleFS.h>

#include "fsutil.h"
#include <Preferences.h>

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

static const char* APP_PATH = "/cfg/app.json";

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
  p.end();

  for (int i = 0; i < MAX_PARTITIONS; i++) appCfg.partName[i] = "";
  if (!fsExists(APP_PATH)) return;
  File f = LittleFS.open(APP_PATH, "r");
  if (!f) return;
  JsonDocument doc;
  if (deserializeJson(doc, f)) { f.close(); return; }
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
  p.end();
}

void appConfigSave() {
  JsonDocument doc;
  JsonArray parts = doc["partitions"].to<JsonArray>();
  for (int i = 0; i < MAX_PARTITIONS; i++) parts.add(appCfg.partName[i]);
  JsonArray zones = doc["zones"].to<JsonArray>();
  for (int i = 0; i < MAX_ZONES; i++) {
    const ZoneCfg& c = appCfg.zones[i];
    JsonObject z = zones.add<JsonObject>();
    z["name"] = c.name;
    z["room"] = c.room;
    z["group"] = c.group;
    z["home"] = c.home;
    z["policy"] = c.policy;
  }
  JsonArray pgms = doc["pgms"].to<JsonArray>();
  for (int i = 0; i < MAX_PGMS; i++) {
    const PgmCfg& c = appCfg.pgms[i];
    JsonObject o = pgms.add<JsonObject>();
    o["name"] = c.name;
    o["pulse"] = c.pulse;
    o["pulseSec"] = c.pulseSec;
    o["show"] = c.show;
  }
  LittleFS.mkdir("/cfg");
  File f = LittleFS.open("/cfg/app.tmp", "w");
  if (!f) return;
  serializeJson(doc, f);
  f.close();
  LittleFS.remove(APP_PATH);
  LittleFS.rename("/cfg/app.tmp", APP_PATH);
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
