#pragma once
#include <Arduino.h>

#include "config.h"

struct SysConfig {
  String ssid, wifiPass, hostname;
  String ssid2, wifiPass2;     // optional fallback Wi-Fi
  uint8_t panelLoginMode = 0;  // 0 = PC password (WinLoad), 1 = user code / PIN (keypad login)
  String pcPassword;          // the panel credential: PC password (mode 0) or user PIN (mode 1)
  String tz, ntp;
  bool mqttEnabled = false;
  String mqttHost, mqttUser, mqttPass, mqttBase;
  uint16_t mqttPort = 1883;
  bool syncPanelClock = true;
  bool wsBridgeAllowed = true;  // raw serial-over-TCP while the port is released
  // Telegram notifications
  bool tgEnabled = false;
  String tgToken, tgChat;
  uint8_t tgPerim = 0;     // perimeter zone open/close: 0 off, 1 when armed, 2 always
  uint8_t tgInterior = 0;  // interior zone open/close:  0 off, 1 when armed, 2 always
  bool tgArm = false;      // arm / disarm events
  bool tgAlarm = true;     // alarm / siren
  bool tgTrouble = false;  // system troubles
};

enum ZoneGroup : uint8_t { GROUP_PERIMETER = 0, GROUP_INTERIOR = 1, GROUP_24H = 2 };
enum LogPolicy : uint8_t { POLICY_ALWAYS = 0, POLICY_ARMED = 1, POLICY_FULL = 2, POLICY_NEVER = 3, POLICY_GROUP_DEFAULT = 255 };

struct ZoneCfg {
  String name;        // empty = use panel label
  String room;
  uint8_t group = GROUP_PERIMETER;
  bool home = true;
  uint8_t policy = POLICY_GROUP_DEFAULT;
};

struct PgmCfg {
  String name;
  bool pulse = false;
  uint8_t pulseSec = 2;
  bool show = false;
};

struct AppConfig {
  String partName[MAX_PARTITIONS];
  ZoneCfg zones[MAX_ZONES];
  PgmCfg pgms[MAX_PGMS];
};

extern SysConfig sysCfg;
extern AppConfig appCfg;

void configBegin();          // loads both (falls back to secrets.h for Wi-Fi)
void sysConfigSave();
void appConfigSave();
uint8_t effectivePolicy(int zoneIndex);  // resolves POLICY_GROUP_DEFAULT
const char* policyName(uint8_t p);
const char* groupName(uint8_t g);
