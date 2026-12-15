#include "mqtt_push.h"

#include <ArduinoJson.h>
#include <PubSubClient.h>
#include <WiFi.h>

#include "appconfig.h"
#include "auth.h"
#include "devlog.h"
#include "panel.h"

static WiFiClient net;
static PubSubClient mq(net);
static uint32_t lastTry = 0, lastStateV = 0, lastStatePush = 0;

bool mqttConnected() { return mq.connected(); }

void mqttBegin() {
  mq.setBufferSize(1024);
}

static String topic(const char* leaf) { return sysCfg.mqttBase + "/" + leaf; }

static void publishState() {
  JsonDocument d;
  {
    AppLock l;
    d["link"] = linkStateName(panel.state());
    JsonArray parts = d["partitions"].to<JsonArray>();
    for (int p = 0; p < MAX_PARTITIONS; p++) {
      const auto& s = panel.partition(p).st;
      JsonObject o = parts.add<JsonObject>();
      o["id"] = p + 1;
      o["mode"] = s.stay ? "stay" : s.sleep ? "sleep" : s.arm ? "full" : "disarmed";
      o["alarm"] = s.alarm;
      o["ready"] = s.ready;
    }
    JsonArray open = d["openZones"].to<JsonArray>();
    for (int z = 0; z < MAX_ZONES; z++)
      if (panel.zone(z).enabled() && panel.zone(z).open) open.add(z + 1);
    d["battery"] = panel.status().battery;
  }
  String s;
  serializeJson(d, s);
  mq.publish(topic("state").c_str(), s.c_str(), true);
}

void mqttLoop() {
  if (!sysCfg.mqttEnabled || sysCfg.mqttHost.isEmpty() || WiFi.status() != WL_CONNECTED) return;
  if (!mq.connected()) {
    if (millis() - lastTry < 10000) return;
    lastTry = millis();
    mq.setServer(sysCfg.mqttHost.c_str(), sysCfg.mqttPort);
    String id = sysCfg.hostname + "-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    String will = topic("availability");
    bool ok = sysCfg.mqttUser.length()
                  ? mq.connect(id.c_str(), sysCfg.mqttUser.c_str(), sysCfg.mqttPass.c_str(), will.c_str(), 0, true, "offline")
                  : mq.connect(id.c_str(), will.c_str(), 0, true, "offline");
    if (!ok) {
      devlog("MQTT: connect to %s:%u failed (state %d)", sysCfg.mqttHost.c_str(), sysCfg.mqttPort, mq.state());
      return;
    }
    devlog("MQTT: connected to %s:%u", sysCfg.mqttHost.c_str(), sysCfg.mqttPort);
    mq.publish(will.c_str(), "online", true);
    lastStateV = 0;
  }
  mq.loop();
  uint32_t v;
  {
    AppLock l;
    v = panel.stateVersion();
  }
  if ((v != lastStateV && millis() - lastStatePush > 1000) || millis() - lastStatePush > 60000) {
    publishState();
    lastStateV = v;
    lastStatePush = millis();
  }
}

void mqttPublishEvent(const LogRec& r, bool stored) {
  if (!mq.connected()) return;
  JsonDocument d;
  d["seq"] = r.seq;
  d["ts"] = r.ts;
  d["major"] = r.major;
  d["minor"] = r.minor;
  d["partition"] = r.partition;
  d["zone"] = r.zone;
  d["text"] = formatEvent(r);
  d["stored"] = stored;
  String s;
  serializeJson(d, s);
  mq.publish(topic("events").c_str(), s.c_str(), false);
}
