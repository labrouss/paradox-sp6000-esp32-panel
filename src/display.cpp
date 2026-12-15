#include "display.h"

#include <U8g2lib.h>
#include <WiFi.h>
#include <Wire.h>

#include "appconfig.h"
#include "auth.h"
#include "config.h"
#include "mqtt_push.h"
#include "panel.h"
#include "web.h"

static U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, OLED_SCL_PIN, OLED_SDA_PIN);
static uint32_t lastPageMs = 0, lastDrawMs = 0, msgUntil = 0;
static int page = 0;
static String msg1, msg2;
static bool ok = false;

void displayBegin() {
  ok = oled.begin();
  if (!ok) return;
  oled.setContrast(120);
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x12_tr);
  oled.drawStr(0, 12, "Paradox panel");
  oled.drawStr(0, 28, "Firmware " FW_VERSION);
  oled.drawStr(0, 44, "Starting...");
  oled.sendBuffer();
}

void displayMessage(const String& a, const String& b, uint32_t ms) {
  msg1 = a;
  msg2 = b;
  msgUntil = millis() + ms;
}

static void header(const char* title, int idx, int count) {
  oled.setFont(u8g2_font_6x12_tr);
  oled.drawStr(0, 10, title);
  // page dots
  for (int i = 0; i < count; i++) {
    int x = 128 - (count - i) * 6;
    if (i == idx) oled.drawDisc(x, 5, 2);
    else oled.drawCircle(x, 5, 2);
  }
  oled.drawHLine(0, 13, 128);
}

static String uptimeStr() {
  uint32_t s = millis() / 1000;
  char b[24];
  if (s >= 86400) snprintf(b, sizeof(b), "%lud %luh", (unsigned long)(s / 86400), (unsigned long)(s % 86400 / 3600));
  else snprintf(b, sizeof(b), "%luh %lum", (unsigned long)(s / 3600), (unsigned long)(s % 3600 / 60));
  return b;
}

void displayLoop() {
  if (!ok) return;
  uint32_t now = millis();
  if (now - lastDrawMs < 500) return;
  lastDrawMs = now;

  oled.clearBuffer();

  // 1. Temporary messages (e.g. "Rebooting")
  if (msgUntil && (int32_t)(now - msgUntil) < 0) {
    oled.setFont(u8g2_font_7x14B_tr);
    oled.drawStr(0, 24, msg1.c_str());
    oled.setFont(u8g2_font_6x12_tr);
    oled.drawStr(0, 44, msg2.c_str());
    oled.sendBuffer();
    return;
  }

  // 2. First-run setup code
  String setup;
  bool alarm = false;
  String mode = "DISARMED";
  LinkState ls;
  {
    AppLock l;
    if (!auth.hasUsers()) setup = auth.setupCode();
    ls = panel.state();
    for (int p = 0; p < MAX_PARTITIONS; p++) {
      const auto& s = panel.partition(p).st;
      if (s.alarm) alarm = true;
      if (p == 0) mode = s.stay ? "STAY" : s.sleep ? "SLEEP" : s.arm ? "ARMED" : "DISARMED";
    }
  }
  extern String apPassword;
  if (apPassword.length()) {
    header("Wi-Fi setup", 0, 1);
    oled.drawStr(0, 26, WiFi.softAPSSID().c_str());
    oled.drawStr(0, 38, ("Pass " + apPassword).c_str());
    oled.drawStr(0, 50, (String(webIsHttps() ? "https://" : "http://") + WiFi.softAPIP().toString()).c_str());
    String err = wifiLastError();
    if (err.length() && (now / 2500) % 2) oled.drawStr(0, 62, err.substring(0, 21).c_str());
    else if (setup.length()) oled.drawStr(0, 62, ("Setup code " + setup).c_str());
    oled.sendBuffer();
    return;
  }
  if (setup.length()) {
    header("First-run setup", 0, 1);
    oled.drawStr(0, 28, "Open in a browser:");
    oled.drawStr(0, 40, (String(webIsHttps() ? "https://" : "http://") + WiFi.localIP().toString()).c_str());
    oled.setFont(u8g2_font_logisoso16_tn);
    oled.drawStr(0, 63, setup.c_str());
    oled.setFont(u8g2_font_6x12_tr);
    oled.drawStr(76, 62, "setup code");
    oled.sendBuffer();
    return;
  }

  // 3. Alarm override: blink full screen
  if (alarm) {
    if ((now / 500) % 2) {
      oled.drawBox(0, 0, 128, 64);
      oled.setDrawColor(0);
    }
    oled.setFont(u8g2_font_logisoso22_tr);
    oled.drawStr(18, 42, "ALARM");
    oled.setDrawColor(1);
    oled.sendBuffer();
    return;
  }

  // 4. Rotating pages
  const int PAGES = 4;
  if (now - lastPageMs > OLED_PAGE_MS) {
    page = (page + 1) % PAGES;
    lastPageMs = now;
  }
  char b[40];
  switch (page) {
    case 0: {  // arm state
      header("Alarm", 0, PAGES);
      oled.setFont(u8g2_font_logisoso18_tr);
      oled.drawStr(0, 42, ls == LinkState::Online ? mode.c_str() : "NO LINK");
      oled.setFont(u8g2_font_6x12_tr);
      int open = 0;
      {
        AppLock l;
        for (int z = 0; z < MAX_ZONES; z++)
          if (panel.zone(z).enabled() && panel.zone(z).open) open++;
      }
      snprintf(b, sizeof(b), "%d zone%s open", open, open == 1 ? "" : "s");
      oled.drawStr(0, 60, b);
      break;
    }
    case 1: {  // connectivity
      header("Network", 1, PAGES);
      if (WiFi.status() == WL_CONNECTED) {
        oled.drawStr(0, 26, WiFi.SSID().c_str());
        snprintf(b, sizeof(b), "%s", WiFi.localIP().toString().c_str());
        oled.drawStr(0, 38, b);
        snprintf(b, sizeof(b), "RSSI %d dBm  %s", WiFi.RSSI(), webIsHttps() ? "HTTPS" : "HTTP");
        oled.drawStr(0, 50, b);
        snprintf(b, sizeof(b), "MQTT %s  WS %d", sysCfg.mqttEnabled ? (mqttConnected() ? "ok" : "down") : "off", webClientCount());
        oled.drawStr(0, 62, b);
      } else {
        oled.drawStr(0, 30, "Wi-Fi not connected");
        oled.drawStr(0, 44, sysCfg.ssid.c_str());
      }
      break;
    }
    case 2: {  // panel link
      header("Panel link", 2, PAGES);
      AppLock l;
      const auto& id = panel.identity();
      if (id.productId) snprintf(b, sizeof(b), "%s fw %u.%02u", px::productName(id.productId), id.fwVersion, id.fwRevision);
      else snprintf(b, sizeof(b), "No panel detected");
      oled.drawStr(0, 26, b);
      snprintf(b, sizeof(b), "State: %s", linkStateName(ls));
      oled.drawStr(0, 38, b);
      const auto& s = panel.stats();
      snprintf(b, sizeof(b), "RX %lu  err %lu", (unsigned long)s.rx, (unsigned long)(s.checksumErrors + s.timeouts));
      oled.drawStr(0, 50, b);
      if (ls == LinkState::Online) snprintf(b, sizeof(b), "Battery %.1f V", panel.status().battery);
      else snprintf(b, sizeof(b), "Check J1 wiring");
      oled.drawStr(0, 62, b);
      break;
    }
    case 3: {  // firmware / device
      header("Device", 3, PAGES);
      oled.drawStr(0, 26, "Firmware " FW_VERSION);
      oled.drawStr(0, 38, ("Up " + uptimeStr()).c_str());
      snprintf(b, sizeof(b), "Heap %u KB", (unsigned)(ESP.getFreeHeap() / 1024));
      oled.drawStr(0, 50, b);
      oled.drawStr(0, 62, clockValid() ? "Clock: NTP synced" : "Clock: not set");
      break;
    }
  }
  oled.sendBuffer();
}
