// While the serial port is "released", the ESP becomes a transparent serial <-> TCP bridge on port 23,
// reachable only from the IP address of the admin who released it. Point a virtual COM port
// (e.g. HW VSP / socat) at it to use BabyWare or PAI, then reconnect the panel from the web UI.
#include <WiFi.h>

#include "appconfig.h"
#include "panel.h"

static WiFiServer bridgeSrv(23);
static WiFiClient bridgeCli;
static IPAddress allowed;
static bool started = false;

void bridgeAllow(const String& ip) {
  AppLock l;
  allowed.fromString(ip);
}

void bridgeLoop() {
  bool released;
  {
    AppLock l;
    released = panel.state() == LinkState::Released;
  }
  if (!released || !sysCfg.wsBridgeAllowed) {
    if (bridgeCli) bridgeCli.stop();
    if (started) { bridgeSrv.end(); started = false; }
    return;
  }
  if (!started) {
    bridgeSrv.begin();
    bridgeSrv.setNoDelay(true);
    started = true;
  }
  if (bridgeSrv.hasClient()) {
    WiFiClient c = bridgeSrv.available();
    if (c.remoteIP() != allowed) c.stop();
    else {
      if (bridgeCli) bridgeCli.stop();
      bridgeCli = c;
    }
  }
  HardwareSerial* port = panel.port();
  uint8_t buf[128];
  if (bridgeCli && bridgeCli.connected()) {
    int n = bridgeCli.available();
    if (n > 0) port->write(buf, bridgeCli.read(buf, n > 128 ? 128 : n));
  }
  int n = port->available();
  if (n > 0) {
    n = port->readBytes(buf, n > 128 ? 128 : n);
    if (bridgeCli && bridgeCli.connected()) bridgeCli.write(buf, n);
  }
}
