#include "web.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_http_server.h>
#include <stdarg.h>
#include <esp_idf_version.h>
#include <esp_system.h>
#include <lwip/sockets.h>
#include <sys/time.h>

#include <memory>

#include "appconfig.h"
#include "fsutil.h"
#include "auth.h"
#include "counters.h"
#include "devlog.h"
#include "event_table.h"
#include "eventlog.h"
#include "panel.h"
#include "telegram.h"

#ifndef WEB_HTTPS
#define WEB_HTTPS 1
#endif
#if WEB_HTTPS
#include <esp_https_server.h>
#endif

#if !defined(CONFIG_HTTPD_WS_SUPPORT)
#warning "CONFIG_HTTPD_WS_SUPPORT is off: the UI falls back to polling"
#endif

static httpd_handle_t srv = nullptr;
static bool g_https = false;
static String g_cert, g_key;
static uint32_t g_cfgVersion = 1;

bool webIsHttps() { return g_https; }

// ------------------------------------------------------------------------------------------------
// Small HTTP helpers
// ------------------------------------------------------------------------------------------------
static String header(httpd_req_t* r, const char* name) {
  size_t l = httpd_req_get_hdr_value_len(r, name);
  if (!l || l > 2048) return "";
  std::unique_ptr<char[]> b(new char[l + 1]);
  if (httpd_req_get_hdr_value_str(r, name, b.get(), l + 1) != ESP_OK) return "";
  return String(b.get());
}

static String cookie(httpd_req_t* r, const char* name) {
  String c = header(r, "Cookie");
  String key = String(name) + "=";
  int i = 0;
  while (i < (int)c.length()) {
    while (i < (int)c.length() && (c[i] == ' ' || c[i] == ';')) i++;
    if (c.startsWith(key, i)) {
      int e = c.indexOf(';', i);
      return c.substring(i + key.length(), e < 0 ? c.length() : e);
    }
    int e = c.indexOf(';', i);
    if (e < 0) break;
    i = e + 1;
  }
  return "";
}

static String queryParam(httpd_req_t* r, const char* key) {
  size_t l = httpd_req_get_url_query_len(r);
  if (!l || l > 512) return "";
  char q[513], v[96];
  if (httpd_req_get_url_query_str(r, q, sizeof(q)) != ESP_OK) return "";
  if (httpd_query_key_value(q, key, v, sizeof(v)) != ESP_OK) return "";
  return String(v);
}

static String clientIp(httpd_req_t* r) {
  int fd = httpd_req_to_sockfd(r);
  struct sockaddr_storage a;
  socklen_t len = sizeof(a);
  if (getpeername(fd, (struct sockaddr*)&a, &len) != 0) return "?";
  if (a.ss_family == AF_INET) {
    return IPAddress(((struct sockaddr_in*)&a)->sin_addr.s_addr).toString();
  }
#if LWIP_IPV6
  if (a.ss_family == AF_INET6) {
    struct sockaddr_in6* s6 = (struct sockaddr_in6*)&a;
    return IPAddress(s6->sin6_addr.un.u32_addr[3]).toString();  // IPv4-mapped
  }
#endif
  return "?";
}

static bool readBody(httpd_req_t* r, String& out, size_t max = 4096) {
  if (r->content_len > max) return false;
  out = "";
  out.reserve(r->content_len + 1);
  char buf[512];
  size_t rem = r->content_len;
  while (rem > 0) {
    int n = httpd_req_recv(r, buf, rem < sizeof(buf) ? rem : sizeof(buf));
    if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (n <= 0) return false;
    out.concat(buf, n);
    rem -= n;
  }
  return true;
}

static void securityHeaders(httpd_req_t* r) {
  httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
  httpd_resp_set_hdr(r, "X-Content-Type-Options", "nosniff");
  httpd_resp_set_hdr(r, "Referrer-Policy", "no-referrer");
  httpd_resp_set_hdr(r, "Content-Security-Policy",
                     "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; connect-src 'self' ws: wss:");
}

static const char* statusLine(int s) {
  switch (s) {
    case 200: return "200 OK";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 409: return "409 Conflict";
    case 423: return "423 Locked";
    case 429: return "429 Too Many Requests";
    case 503: return "503 Service Unavailable";
    default: return "500 Internal Server Error";
  }
}

static esp_err_t sendJson(httpd_req_t* r, JsonDocument& d, int status = 200) {
  String s;
  serializeJson(d, s);
  httpd_resp_set_status(r, statusLine(status));
  httpd_resp_set_type(r, "application/json");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  securityHeaders(r);
  return httpd_resp_send(r, s.c_str(), s.length());
}

static esp_err_t sendErr(httpd_req_t* r, int status, const String& msg) {
  JsonDocument d;
  d["error"] = msg;
  return sendJson(r, d, status);
}

static esp_err_t sendOk(httpd_req_t* r) {
  JsonDocument d;
  d["ok"] = true;
  return sendJson(r, d);
}

static esp_err_t sendCmdResult(httpd_req_t* r, Panel::CmdResult res) {
  switch (res) {
    case Panel::CmdResult::Accepted: return sendOk(r);
    case Panel::CmdResult::Refused: return sendErr(r, 502, "Panel refused the command");
    case Panel::CmdResult::NoResponse: return sendErr(r, 504, "No reply from the panel");
    default: return sendErr(r, 503, "Panel not connected");
  }
}

struct Ctx {
  httpd_req_t* r;
  String ip;
  String token;
  int user = -1;
  JsonDocument body;
};

static bool authenticate(Ctx& c) {
  c.token = cookie(c.r, "sid");
  AppLock l;
  c.user = auth.validate(c.token.c_str(), c.ip.c_str());
  return c.user >= 0;
}

static bool isAdmin(const Ctx& c) {
  AppLock l;
  return c.user >= 0 && auth.user(c.user).role == ROLE_ADMIN;
}

static String userName(int u) {
  AppLock l;
  return (u >= 0 && u < MAX_APP_USERS) ? String(auth.user(u).name) : String("?");
}

static void logWeb(uint8_t major, uint8_t minor, const String& who, uint8_t partition = 0, uint8_t zone = 0) {
  LogRec r{};
  r.major = major;
  r.minor = minor;
  strncpy(r.label, who.c_str(), sizeof(r.label));
  devlog("Web: %s", formatEvent(r).c_str());
  r.ts = nowEpoch();
  r.major = major;
  r.minor = minor;
  r.partition = partition;
  r.zone = zone;
  r.cat = CAT_WEB;
  r.level = 20;
  r.flags = LF_WEB;
  strncpy(r.label, who.c_str(), sizeof(r.label));
  {
    AppLock l;
    eventLog.append(r);
  }
  webPushEvent(r, true);
}

static uint32_t codeVal(JsonVariantConst v) {
  if (v.is<const char*>()) return (uint32_t)atol(v.as<const char*>());
  return v | 0UL;
}

// PIN step-up for commands
static bool requirePin(Ctx& c) {
  String err;
  const char* pin = c.body["pin"] | "";
  bool ok;
  {
    AppLock l;
    ok = auth.checkPin(c.user, pin, err);
  }
  if (!ok) sendErr(c.r, 403, err);
  return ok;
}

// ------------------------------------------------------------------------------------------------
// JSON builders
// ------------------------------------------------------------------------------------------------
static String zoneName(int i) {
  if (appCfg.zones[i].name.length()) return appCfg.zones[i].name;
  return panel.zone(i).label;
}
static String partName(int i) {
  if (appCfg.partName[i].length()) return appCfg.partName[i];
  return panel.partition(i).label;
}
static String pgmName(int i) {
  if (appCfg.pgms[i].name.length()) return appCfg.pgms[i].name;
  return panel.pgmInfo(i).label;
}

static const char* partMode(const px::PartitionStatus& s) {
  if (s.stay) return "stay";
  if (s.sleep) return "sleep";
  if (s.arm) return "full";
  return "disarmed";
}

static void buildState(JsonDocument& d, int user) {
  AppLock l;
  d["type"] = "state";
  d["v"] = panel.stateVersion();
  d["fw"] = FW_VERSION;
  d["time"] = nowEpoch();
  d["clock"] = clockValid();
  if (user >= 0) {
    d["me"]["name"] = auth.user(user).name;
    d["me"]["role"] = auth.user(user).role == ROLE_ADMIN ? "admin" : "operator";
  }
  JsonObject link = d["link"].to<JsonObject>();
  link["state"] = linkStateName(panel.state());
  link["model"] = px::productName(panel.identity().productId);
  char fw[16];
  snprintf(fw, sizeof(fw), "%u.%02u", panel.identity().fwVersion, panel.identity().fwRevision);
  link["fw"] = fw;
  if (panel.state() == LinkState::Released) link["releaseLeft"] = (int32_t)(panel.releaseUntilMs() - millis()) / 1000;
  link["lastRxAgo"] = panel.stats().lastRxMs ? (millis() - panel.stats().lastRxMs) / 1000 : -1;

  JsonObject wifi = d["wifi"].to<JsonObject>();
  wifi["rssi"] = WiFi.RSSI();
  wifi["ssid"] = WiFi.SSID();
  wifi["ip"] = WiFi.localIP().toString();

  const auto& st = panel.status();
  JsonObject pw = d["power"].to<JsonObject>();
  pw["vdc"] = st.vdc;
  pw["battery"] = st.battery;
  pw["dc"] = st.dc;
  JsonArray tr = d["troubles"].to<JsonArray>();
  for (int b = 0; b < 5; b++)
    for (int bit = 0; bit < 8; bit++)
      if (st.troubles[b] & (1 << bit)) {
        const char* n = px::troubleName(b, bit);
        if (n) tr.add(n);
      }

  JsonArray parts = d["partitions"].to<JsonArray>();
  for (int p = 0; p < MAX_PARTITIONS; p++) {
    int zc = 0;
    for (int z = 0; z < MAX_ZONES; z++)
      if (panel.zone(z).enabled() && panel.zone(z).partition == p + 1) zc++;
    if (zc == 0 && p > 0) continue;  // hide unused partitions
    const auto& s = panel.partition(p).st;
    JsonObject o = parts.add<JsonObject>();
    o["id"] = p + 1;
    o["name"] = partName(p);
    o["panelName"] = panel.partition(p).label;
    o["mode"] = partMode(s);
    o["alarm"] = s.alarm;
    o["entry"] = s.entryDelay;
    o["exit"] = s.exitDelay;
    o["ready"] = s.ready;
    o["memory"] = s.alarmMemory;
    o["bypassed"] = s.bypassedZones;
    o["zones"] = zc;
  }

  JsonArray zones = d["zones"].to<JsonArray>();
  for (int z = 0; z < MAX_ZONES; z++) {
    const ZoneInfo& zi = panel.zone(z);
    if (!zi.enabled()) continue;
    const ZoneCfg& c = appCfg.zones[z];
    JsonObject o = zones.add<JsonObject>();
    o["id"] = z + 1;
    o["name"] = zoneName(z);
    o["panelName"] = zi.label;
    o["room"] = c.room;
    o["group"] = groupName(c.group);
    o["home"] = c.home;
    o["policy"] = policyName(c.policy);
    o["effPolicy"] = policyName(effectivePolicy(z));
    o["def"] = px::zoneDefinitionName(zi.definition);
    o["partition"] = zi.partition;
    o["bypassable"] = zi.bypassable;
    o["open"] = zi.open;
    o["tamper"] = zi.tamper;
    o["fire"] = zi.fire;
    o["alarm"] = zi.alarm;
    o["memory"] = zi.wasInAlarm;
    o["bypassed"] = zi.bypassed;
    o["lowBattery"] = zi.lowBattery;
  }

  JsonArray pgms = d["pgms"].to<JsonArray>();
  for (int i = 0; i < MAX_PGMS; i++) {
    const PgmCfg& c = appCfg.pgms[i];
    if (!c.show) continue;
    JsonObject o = pgms.add<JsonObject>();
    o["id"] = i + 1;
    o["name"] = pgmName(i);
    o["on"] = panel.pgmInfo(i).on;
    o["pulse"] = c.pulse;
    o["pulseSec"] = c.pulseSec;
  }
}

static const char* catName(uint8_t c) {
  static const char* N[] = {"alarm", "arm", "zone", "trouble", "system", "web"};
  return c <= 5 ? N[c] : "system";
}

static void eventJson(JsonObject o, const LogRec& r) {
  o["seq"] = r.seq;
  o["ts"] = r.ts;
  o["cat"] = catName(r.cat);
  o["level"] = r.level;
  o["text"] = formatEvent(r);
  o["zone"] = r.zone;
  o["partition"] = r.partition;
  o["major"] = r.major;
  o["minor"] = r.minor;
  o["web"] = (bool)(r.flags & LF_WEB);
}

// ------------------------------------------------------------------------------------------------
// WebSocket push
// ------------------------------------------------------------------------------------------------
struct WsClient {
  int fd;
  char token[33];
};
static WsClient wsc[MAX_WS_CLIENTS];
static int wsCount = 0;

int webClientCount() {
  AppLock l;
  return wsCount;
}

#ifdef CONFIG_HTTPD_WS_SUPPORT
struct WsMsg {
  String text;
};

static void wsWork(void* arg) {
  std::unique_ptr<WsMsg> m((WsMsg*)arg);
  AppLock l;
  for (int i = 0; i < wsCount;) {
    WsClient& c = wsc[i];
    bool alive = httpd_ws_get_fd_info(srv, c.fd) == HTTPD_WS_CLIENT_WEBSOCKET;
    bool valid = alive && auth.validate(c.token, nullptr) >= 0;
    if (!valid) {
      if (alive) httpd_sess_trigger_close(srv, c.fd);
      wsc[i] = wsc[--wsCount];
      continue;
    }
    httpd_ws_frame_t f = {};
    f.type = HTTPD_WS_TYPE_TEXT;
    f.payload = (uint8_t*)m->text.c_str();
    f.len = m->text.length();
    f.final = true;
    httpd_ws_send_frame_async(srv, c.fd, &f);
    i++;
  }
}
#endif

static void wsQueue(const String& s) {
#ifdef CONFIG_HTTPD_WS_SUPPORT
  if (!srv || webClientCount() == 0) return;
  WsMsg* m = new WsMsg{s};
  if (httpd_queue_work(srv, wsWork, m) != ESP_OK) delete m;
#else
  (void)s;
#endif
}

void webPushEvent(const LogRec& r, bool stored) {
  if (webClientCount() == 0) return;
  JsonDocument d;
  d["type"] = "event";
  eventJson(d["e"].to<JsonObject>(), r);
  d["e"]["stored"] = stored;
  String s;
  serializeJson(d, s);
  wsQueue(s);
}

void webPushToast(const String& kind, const String& text) {
  JsonDocument d;
  d["type"] = "toast";
  d["kind"] = kind;
  d["text"] = text;
  String s;
  serializeJson(d, s);
  wsQueue(s);
}

void webLoop() {
  static uint32_t lastV = 0, lastCfg = 0, lastPush = 0;
  if (webClientCount() == 0) return;
  uint32_t v;
  {
    AppLock l;
    v = panel.stateVersion();
  }
  bool changed = v != lastV || g_cfgVersion != lastCfg;
  if ((changed && millis() - lastPush > 500) || millis() - lastPush > 10000) {
    JsonDocument d;
    buildState(d, -1);
    String s;
    serializeJson(d, s);
    wsQueue(s);
    lastV = v;
    lastCfg = g_cfgVersion;
    lastPush = millis();
  }
}

#ifdef CONFIG_HTTPD_WS_SUPPORT
static esp_err_t wsHandler(httpd_req_t* r) {
  if (r->method == HTTP_GET) {
    Ctx c;
    c.r = r;
    c.ip = clientIp(r);
    if (!authenticate(c)) return ESP_FAIL;
    AppLock l;
    int fd = httpd_req_to_sockfd(r);
    for (int i = 0; i < wsCount; i++)
      if (wsc[i].fd == fd) return ESP_OK;
    if (wsCount >= MAX_WS_CLIENTS) {  // drop the oldest
      httpd_sess_trigger_close(srv, wsc[0].fd);
      wsc[0] = wsc[--wsCount];
    }
    wsc[wsCount].fd = fd;
    strncpy(wsc[wsCount].token, c.token.c_str(), 32);
    wsc[wsCount].token[32] = 0;
    wsCount++;
    return ESP_OK;
  }
  httpd_ws_frame_t f = {};
  f.type = HTTPD_WS_TYPE_TEXT;
  esp_err_t e = httpd_ws_recv_frame(r, &f, 0);
  if (e != ESP_OK) return e;
  if (f.len > 128) return ESP_FAIL;
  uint8_t buf[129];
  f.payload = buf;
  if (f.len) e = httpd_ws_recv_frame(r, &f, f.len);
  return e;  // client messages are keepalives only
}
#endif

// ------------------------------------------------------------------------------------------------
// Static files (gzipped UI in LittleFS /www)
// ------------------------------------------------------------------------------------------------
static const char* mimeFor(const String& p) {
  if (p.endsWith(".html")) return "text/html; charset=utf-8";
  if (p.endsWith(".js")) return "application/javascript";
  if (p.endsWith(".css")) return "text/css";
  if (p.endsWith(".svg")) return "image/svg+xml";
  if (p.endsWith(".png")) return "image/png";
  if (p.endsWith(".json") || p.endsWith(".webmanifest")) return "application/manifest+json";
  return "application/octet-stream";
}

static esp_err_t staticHandler(httpd_req_t* r) {
  String uri(r->uri);
  int q = uri.indexOf('?');
  if (q >= 0) uri = uri.substring(0, q);
  if (uri == "/" || uri.indexOf('.') < 0) uri = "/index.html";  // SPA routes
  if (uri.indexOf("..") >= 0) return sendErr(r, 404, "Not found");
  String path = "/www" + uri + ".gz";
  bool gz = true;
  if (!fsExists(path)) {
    path = "/www" + uri;
    gz = false;
    if (!fsExists(path)) {
      httpd_resp_set_status(r, "404 Not Found");
      return httpd_resp_send(r, nullptr, 0);
    }
  }
  File f = LittleFS.open(path, "r");
  if (!f) return sendErr(r, 500, "Read error");
  httpd_resp_set_type(r, mimeFor(uri));
  if (gz) httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(r, "Cache-Control", uri == "/index.html" ? "no-cache" : "max-age=3600");
  securityHeaders(r);
  char buf[1024];
  size_t n;
  while ((n = f.read((uint8_t*)buf, sizeof(buf))) > 0) {
    if (httpd_resp_send_chunk(r, buf, n) != ESP_OK) {
      f.close();
      httpd_resp_sendstr_chunk(r, nullptr);
      return ESP_FAIL;
    }
  }
  f.close();
  return httpd_resp_send_chunk(r, nullptr, 0);
}

// ------------------------------------------------------------------------------------------------
// GET /api/*
// ------------------------------------------------------------------------------------------------
static esp_err_t apiStats(Ctx& c) {
  String ps = queryParam(c.r, "period");
  StatPeriod p = ps == "day" ? SP_DAY : ps == "week" ? SP_WEEK : ps == "year" ? SP_YEAR : SP_MONTH;
  int zone = queryParam(c.r, "zone").toInt();
  time_t now = time(nullptr);
  JsonDocument d;
  AppLock l;
  d["period"] = ps.length() ? ps : "month";
  d["clock"] = clockValid();
  int y, m, dd;
  Counters::civilFromDays(Counters::localDay(now), &y, &m, &dd);
  d["today"]["y"] = y;
  d["today"]["m"] = m;
  d["today"]["d"] = dd;
  uint32_t buf[30];
  int n = counters.series(p, zone, buf, now);
  JsonArray b = d["buckets"].to<JsonArray>();
  for (int i = 0; i < n; i++) b.add(buf[i]);
  d["zone"] = zone;
  JsonArray zs = d["zones"].to<JsonArray>();
  uint32_t total = 0, best = 0;
  int bestZone = 0;
  for (int z = 0; z < MAX_ZONES; z++) {
    if (!panel.zone(z).enabled()) continue;
    uint32_t t = counters.total(p, z + 1, now);
    total += t;
    if (t > best) { best = t; bestZone = z + 1; }
    JsonObject o = zs.add<JsonObject>();
    o["id"] = z + 1;
    o["name"] = zoneName(z);
    o["count"] = t;
  }
  d["total"] = total;
  d["armed"] = counters.armedTotal(p, now);
  d["busiest"] = bestZone ? zoneName(bestZone - 1) : String("-");
  return sendJson(c.r, d);
}

static esp_err_t apiStatsCsv(Ctx& c) {
  String ps = queryParam(c.r, "period");
  StatPeriod p = ps == "day" ? SP_DAY : ps == "week" ? SP_WEEK : ps == "year" ? SP_YEAR : SP_MONTH;
  time_t now = time(nullptr);
  String csv = "zone_id,zone_name";
  uint32_t buf[30];
  int n;
  {
    AppLock l;
    n = counters.series(p, 0, buf, now);
    for (int i = 0; i < n; i++) csv += ",b" + String(i);
    csv += ",total\n";
    for (int z = 0; z < MAX_ZONES; z++) {
      if (!panel.zone(z).enabled()) continue;
      int k = counters.series(p, z + 1, buf, now);
      String name = zoneName(z);
      name.replace("\"", "'");
      csv += String(z + 1) + ",\"" + name + "\"";
      uint32_t t = 0;
      for (int i = 0; i < k; i++) { csv += "," + String(buf[i]); t += buf[i]; }
      csv += "," + String(t) + "\n";
    }
  }
  httpd_resp_set_type(c.r, "text/csv");
  httpd_resp_set_hdr(c.r, "Content-Disposition", "attachment; filename=\"zone-triggers.csv\"");
  securityHeaders(c.r);
  return httpd_resp_send(c.r, csv.c_str(), csv.length());
}

static void diagJson(JsonDocument& d, int packets) {
  AppLock l;
  const LinkStats& s = panel.stats();
  JsonObject link = d["link"].to<JsonObject>();
  link["state"] = linkStateName(panel.state());
  link["sessionSec"] = panel.state() == LinkState::Online ? (millis() - s.sessionStartMs) / 1000 : 0;
  link["lastRxMs"] = s.lastRxMs ? millis() - s.lastRxMs : -1;
  link["avgResponseMs"] = s.respCount ? s.respTotalMs / s.respCount : 0;
  link["rxBytes"] = s.rxBytes;
  link["discardedBytes"] = s.discardedBytes;
  link["rx"] = s.rx;
  link["tx"] = s.tx;
  link["checksumErrors"] = s.checksumErrors;
  link["timeouts"] = s.timeouts;
  link["relogins"] = s.relogins;
  link["errors"] = s.errors;
  link["lastError"] = s.lastError ? px::errorText(s.lastError) : "";
  link["uart"] = "UART2 RX" + String(PANEL_RX_PIN) + " TX" + String(PANEL_TX_PIN) + " " + String(PANEL_BAUD) + " 8N1";
  JsonArray pm = link["perMinute"].to<JsonArray>();
  uint32_t minute = millis() / 60000;
  for (int i = 29; i >= 0; i--) pm.add(minute >= (uint32_t)i ? s.perMinute[(minute - i) % 30] : 0);

  const auto& id = panel.identity();
  JsonObject p = d["panel"].to<JsonObject>();
  p["model"] = px::productName(id.productId);
  p["label"] = id.model;
  char fw[24];
  snprintf(fw, sizeof(fw), "%u.%02u build %u", id.fwVersion, id.fwRevision, id.fwBuild);
  p["firmware"] = fw;
  char sn[12];
  snprintf(sn, sizeof(sn), "%02x%02x%02x%02x", id.serial[0], id.serial[1], id.serial[2], id.serial[3]);
  p["serial"] = sn;
  p["panelId"] = id.panelId;
  p["labelsLoaded"] = panel.labelsLoaded();
  p["labelsEpoch"] = panel.labelsLoadedEpoch();
  p["partitionBase"] = panel.partitionsZeroBased() ? 0 : 1;
  const auto& st = panel.status();
  char pt[24];
  snprintf(pt, sizeof(pt), "%04d-%02d-%02d %02d:%02d", st.panelYear, st.panelMonth, st.panelDay, st.panelHour, st.panelMinute);
  p["clock"] = pt;
  int en = 0;
  for (int z = 0; z < MAX_ZONES; z++)
    if (panel.zone(z).enabled()) en++;
  p["zonesEnabled"] = en;

  JsonObject e = d["esp"].to<JsonObject>();
  e["fw"] = FW_VERSION;
  e["built"] = __DATE__ " " __TIME__;
  e["uptime"] = millis() / 1000;
  e["reset"] = (int)esp_reset_reason();
  e["heap"] = ESP.getFreeHeap();
  e["heapMin"] = ESP.getMinFreeHeap();
  e["fsUsed"] = LittleFS.usedBytes();
  e["fsTotal"] = LittleFS.totalBytes();
  e["ssid"] = WiFi.SSID();
  e["channel"] = WiFi.channel();
  e["rssi"] = WiFi.RSSI();
  e["ip"] = WiFi.localIP().toString();
  e["mac"] = WiFi.macAddress();
  e["hostname"] = sysCfg.hostname;
  e["clock"] = clockValid();
  e["https"] = g_https;
  e["wsClients"] = wsCount;
  e["events"] = eventLog.count();

  JsonArray pk = d["packets"].to<JsonArray>();
  int n = panel.packetCount();
  if (packets < n) n = packets;
  for (int i = 0; i < n; i++) {
    const PacketRec& pr = panel.packet(i);
    JsonObject o = pk.add<JsonObject>();
    o["ago"] = millis() - pr.ms;
    o["ts"] = pr.epoch;
    o["dir"] = pr.tx ? "TX" : "RX";
    String hex;
    for (size_t k = 0; k < px::FRAME; k++) {
      char h[4];
      snprintf(h, sizeof(h), "%02X ", pr.data[k]);
      hex += h;
    }
    hex.trim();
    o["hex"] = hex;
    px::ReplyType t = px::classify(pr.data, false);
    const char* name = "Frame";
    if (pr.tx) {
      switch (pr.data[0]) {
        case 0x72: name = "Initiate communication"; break;
        case 0x5F: name = "Start communication"; break;
        case 0x00: name = "Login (PC password)"; break;
        case 0x50: name = pr.data[2] == 0x80 ? "Read status" : "Read EEPROM"; break;
        case 0x40: name = "Perform action"; break;
        case 0x30: name = "Set time"; break;
        case 0x70: name = "Close connection"; break;
      }
    } else {
      switch (t) {
        case px::R_INITIATE: name = "Panel identity"; break;
        case px::R_START: name = "Start reply"; break;
        case px::R_LOGIN_OK: name = "Login accepted"; break;
        case px::R_STATUS: name = "Status block"; break;
        case px::R_EEPROM: name = "EEPROM data"; break;
        case px::R_ACTION: name = "Action accepted"; break;
        case px::R_SETTIME: name = "Time set"; break;
        case px::R_ERROR: name = "Error / start reply"; break;
        case px::R_EVENT: name = "Live event"; break;
        default: break;
      }
    }
    o["name"] = name;
    if (pr.tx && pr.data[0] == 0x00) o["hex"] = "00 .. (contains PC password, hidden)";
  }
}


// One-shot human-readable diagnostic summary (Diagnostics > Download summary)
static String diagSummary() {
  AppLock l;
  String o;
  o.reserve(16000);
  char b[180];
  auto line = [&](const char* t) { o += t; o += "\n"; };
  auto f = [&](const char* fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a); o += b; o += "\n"; };

  time_t now = time(nullptr);
  char ts[32] = "unknown";
  if (clockValid()) { struct tm lt; localtime_r(&now, &lt); strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &lt); }
  line("Paradox ESP32 Operator Panel - Diagnostic Summary");
  f("Generated   : %s%s", ts, clockValid() ? "" : " (NTP clock not set)");

  line("");
  line("== Device ==");
  f("Firmware    : %s (built %s)", FW_VERSION, __DATE__ " " __TIME__);
  f("Uptime      : %lu s", (unsigned long)(millis() / 1000));
  f("Reset reason: %d", (int)esp_reset_reason());
  f("Free heap   : %u KB (min %u KB)", (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getMinFreeHeap() / 1024));
  f("Storage     : %u / %u KB used", (unsigned)(LittleFS.usedBytes() / 1024), (unsigned)(LittleFS.totalBytes() / 1024));
  f("Stored events: %lu", (unsigned long)eventLog.count());

  line("");
  line("== Network ==");
  f("Hostname    : %s", sysCfg.hostname.c_str());
  f("Wi-Fi       : %s  %d dBm  ch %d", WiFi.SSID().c_str(), WiFi.RSSI(), WiFi.channel());
  f("IP / MAC    : %s / %s", WiFi.localIP().toString().c_str(), WiFi.macAddress().c_str());
  f("HTTPS       : %s", webIsHttps() ? "yes" : "no (plain HTTP)");
  f("MQTT        : %s", sysCfg.mqttEnabled ? "enabled" : "off");

  line("");
  line("== Panel ==");
  const auto& id = panel.identity();
  f("Model/label : %s / %s", px::productName(id.productId), id.model);
  f("Firmware    : %u.%02u build %u", id.fwVersion, id.fwRevision, id.fwBuild);
  f("Panel ID    : %04X", id.panelId);
  f("Login mode  : %s", sysCfg.panelLoginMode == 1 ? "user PIN" : sysCfg.panelLoginMode == 2 ? "auto" : "PC password");
  f("Link state  : %s", linkStateName(panel.state()));
  f("Labels loaded: %s", panel.labelsLoaded() ? "yes" : "no");
  f("Partition base: %d", panel.partitionsZeroBased() ? 0 : 1);
  const auto& st = panel.status();
  f("Power       : bus %.1f V  battery %.1f V  dc %.1f V", st.vdc, st.battery, st.dc);
  f("Panel clock : %04d-%02d-%02d %02d:%02d", st.panelYear, st.panelMonth, st.panelDay, st.panelHour, st.panelMinute);
  {
    String tr;
    for (int bi = 0; bi < 5; bi++)
      for (int bit = 0; bit < 8; bit++)
        if (st.troubles[bi] & (1 << bit)) { const char* n = px::troubleName(bi, bit); if (n) { if (tr.length()) tr += ", "; tr += n; } }
    f("Troubles    : %s", tr.length() ? tr.c_str() : "none");
  }

  line("");
  line("== Serial link health ==");
  const auto& ls = panel.stats();
  f("Packets RX/TX: %lu / %lu", (unsigned long)ls.rx, (unsigned long)ls.tx);
  f("Raw bytes   : %lu (%lu unusable)", (unsigned long)ls.rxBytes, (unsigned long)ls.discardedBytes);
  f("Checksum err: %lu", (unsigned long)ls.checksumErrors);
  f("Timeouts    : %lu", (unsigned long)ls.timeouts);
  f("Re-logins   : %lu", (unsigned long)ls.relogins);
  f("Avg response: %lu ms", ls.respCount ? (unsigned long)(ls.respTotalMs / ls.respCount) : 0);
  f("Last error  : %s", ls.lastError ? px::errorText(ls.lastError) : "-");

  line("");
  line("== Partitions ==");
  for (int p = 0; p < MAX_PARTITIONS; p++) {
    int zc = 0;
    for (int z = 0; z < MAX_ZONES; z++) if (panel.zone(z).enabled() && panel.zone(z).partition == p + 1) zc++;
    if (zc == 0 && p > 0) continue;
    const auto& ps = panel.partition(p).st;
    const char* mode = ps.stay ? "stay" : ps.sleep ? "sleep" : ps.arm ? "full" : "disarmed";
    String name = appCfg.partName[p].length() ? appCfg.partName[p] : String(panel.partition(p).label);
    f("P%d %-14s %-9s zones=%d alarm=%d ready=%d", p + 1, name.c_str(), mode, zc, ps.alarm, ps.ready);
  }

  line("");
  line("== Zones ==");
  line("id name                 part def                state");
  for (int z = 0; z < MAX_ZONES; z++) {
    const ZoneInfo& zi = panel.zone(z);
    if (!zi.enabled()) continue;
    String name = appCfg.zones[z].name.length() ? appCfg.zones[z].name : String(zi.label);
    const char* state = zi.alarm ? "ALARM" : zi.tamper ? "tamper" : zi.bypassed ? "bypassed" : zi.open ? "open" : "closed";
    f("%02d %-20s P%d   %-18s %s", z + 1, name.c_str(), zi.partition, px::zoneDefinitionName(zi.definition), state);
  }

  line("");
  line("== Recent device log ==");
  devlogRead(0, [&](const DevLogLine& dl) {
    char pre[20];
    if (dl.ts) { time_t t = dl.ts; struct tm lt; localtime_r(&t, &lt); strftime(pre, sizeof(pre), "%H:%M:%S", &lt); }
    else snprintf(pre, sizeof(pre), "+%lus", (unsigned long)(dl.ms / 1000));
    o += pre; o += " "; o += dl.text; o += "\n";
  });

  line("");
  line("== Recent panel frames (newest first, login masked) ==");
  int n = panel.packetCount();
  if (n > 24) n = 24;
  for (int i = 0; i < n; i++) {
    const PacketRec& pr = panel.packet(i);
    if (pr.tx && pr.data[0] == 0x00) { f("%6lums %s login frame (hidden)", (unsigned long)(millis() - pr.ms), pr.tx ? "TX" : "RX"); continue; }
    char hex[px::FRAME * 3 + 1];
    for (size_t k = 0; k < px::FRAME; k++) snprintf(hex + k * 3, 4, "%02X ", pr.data[k]);
    hex[px::FRAME * 3 - 1] = 0;
    f("%6lums %s %s", (unsigned long)(millis() - pr.ms), pr.tx ? "TX" : "RX", hex);
  }
  return o;
}

static esp_err_t apiGet(httpd_req_t* r) {
  Ctx c;
  c.r = r;
  c.ip = clientIp(r);
  String uri(r->uri);
  int q = uri.indexOf('?');
  if (q >= 0) uri = uri.substring(0, q);

  if (uri == "/api/setup") {
    JsonDocument d;
    AppLock l;
    d["needed"] = !auth.hasUsers();
    d["clock"] = clockValid();
    d["https"] = g_https;
    d["ap"] = (bool)(WiFi.getMode() & WIFI_AP);
    if (!auth.hasUsers()) {
      d["ssid"] = sysCfg.ssid;
      d["wifiError"] = wifiLastError();
    }
    return sendJson(r, d);
  }
  if (uri == "/api/setup/scan") {
    {
      AppLock l;
      if (auth.hasUsers()) return sendErr(r, 409, "Setup already completed");
    }
    int n = WiFi.scanNetworks(false, true);  // blocking, ~3 s, includes hidden
    JsonDocument d;
    JsonArray a = d["networks"].to<JsonArray>();
    for (int i = 0; i < n && i < 30; i++) {
      if (WiFi.SSID(i).isEmpty()) continue;
      JsonObject o = a.add<JsonObject>();
      o["ssid"] = WiFi.SSID(i);
      o["rssi"] = WiFi.RSSI(i);
      o["ch"] = WiFi.channel(i);
      wifi_auth_mode_t m = WiFi.encryptionType(i);
      o["security"] = m == WIFI_AUTH_OPEN ? "open" : m == WIFI_AUTH_WPA3_PSK ? "WPA3 only (not supported)" : m == WIFI_AUTH_WPA2_WPA3_PSK ? "WPA2/WPA3" : "WPA2";
    }
    WiFi.scanDelete();
    return sendJson(r, d);
  }
  if (!authenticate(c)) return sendErr(r, 401, "Not signed in");

  if (uri == "/api/state" || uri == "/api/me") {
    JsonDocument d;
    buildState(d, c.user);
    return sendJson(r, d);
  }
  if (uri == "/api/events") {
    String cs = queryParam(r, "cat");
    int cat = -1;
    static const char* N[] = {"alarm", "arm", "zone", "trouble", "system", "web"};
    for (int i = 0; i < 6; i++)
      if (cs == N[i]) cat = i;
    uint32_t before = (uint32_t)queryParam(r, "before").toInt();
    int limit = queryParam(r, "limit").toInt();
    if (limit <= 0 || limit > 100) limit = 50;
    JsonDocument d;
    JsonArray a = d["events"].to<JsonArray>();
    AppLock l;
    eventLog.query(cat, before, limit, [&](const LogRec& rec) { eventJson(a.add<JsonObject>(), rec); });
    d["count"] = eventLog.count();
    d["capacity"] = EVENT_LOG_CAPACITY;
    return sendJson(r, d);
  }
  if (uri == "/api/stats") return apiStats(c);
  if (uri == "/api/stats.csv") return apiStatsCsv(c);
  if (uri == "/api/config") {
    JsonDocument d;
    AppLock l;
    JsonArray pa = d["partitions"].to<JsonArray>();
    for (int p = 0; p < MAX_PARTITIONS; p++) {
      JsonObject o = pa.add<JsonObject>();
      o["id"] = p + 1;
      o["name"] = appCfg.partName[p];
      o["panelName"] = panel.partition(p).label;
    }
    JsonArray za = d["zones"].to<JsonArray>();
    for (int z = 0; z < MAX_ZONES; z++) {
      const ZoneInfo& zi = panel.zone(z);
      const ZoneCfg& zc = appCfg.zones[z];
      JsonObject o = za.add<JsonObject>();
      o["id"] = z + 1;
      o["enabled"] = zi.enabled();
      o["name"] = zc.name;
      o["panelName"] = zi.label;
      o["room"] = zc.room;
      o["group"] = groupName(zc.group);
      o["home"] = zc.home;
      o["policy"] = policyName(zc.policy);
      o["effPolicy"] = policyName(effectivePolicy(z));
      o["def"] = px::zoneDefinitionName(zi.definition);
      o["partition"] = zi.partition;
      o["bypassable"] = zi.bypassable;
    }
    JsonArray ga = d["pgms"].to<JsonArray>();
    for (int i = 0; i < MAX_PGMS; i++) {
      const PgmCfg& pc = appCfg.pgms[i];
      JsonObject o = ga.add<JsonObject>();
      o["id"] = i + 1;
      o["name"] = pc.name;
      o["panelName"] = panel.pgmInfo(i).label;
      o["pulse"] = pc.pulse;
      o["pulseSec"] = pc.pulseSec;
      o["show"] = pc.show;
    }
    return sendJson(r, d);
  }
  if (uri == "/api/diag") {
    JsonDocument d;
    diagJson(d, queryParam(r, "packets").length() ? queryParam(r, "packets").toInt() : 20);
    return sendJson(r, d);
  }
  if (uri == "/api/diag/summary.txt") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    String out = diagSummary();
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(r, "Content-Disposition", "attachment; filename=\"paradox-summary.txt\"");
    securityHeaders(r);
    return httpd_resp_send(r, out.c_str(), out.length());
  }
    if (uri == "/api/diag/report") {
    JsonDocument d;
    diagJson(d, PACKET_RING_SIZE);
    String s;
    serializeJsonPretty(d, s);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_set_hdr(r, "Content-Disposition", "attachment; filename=\"paradox-diagnostics.json\"");
    securityHeaders(r);
    return httpd_resp_send(r, s.c_str(), s.length());
  }
  if (uri == "/api/log" || uri == "/api/log.txt") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    uint32_t after = (uint32_t)queryParam(r, "after").toInt();
    if (uri == "/api/log.txt") {
      String out;
      devlogRead(0, [&](const DevLogLine& l) {
        char pre[40];
        if (l.ts) { time_t t = l.ts; struct tm lt; localtime_r(&t, &lt); strftime(pre, sizeof(pre), "%Y-%m-%d %H:%M:%S ", &lt); }
        else snprintf(pre, sizeof(pre), "[%10lu ms] ", (unsigned long)l.ms);
        out += pre;
        out += l.text;
        out += "\n";
      });
      httpd_resp_set_type(r, "text/plain; charset=utf-8");
      httpd_resp_set_hdr(r, "Content-Disposition", "attachment; filename=\"paradox-device-log.txt\"");
      securityHeaders(r);
      return httpd_resp_send(r, out.c_str(), out.length());
    }
    JsonDocument d;
    JsonArray a = d["lines"].to<JsonArray>();
    devlogRead(after, [&](const DevLogLine& l) {
      JsonObject o = a.add<JsonObject>();
      o["seq"] = l.seq;
      o["ms"] = l.ms;
      o["ts"] = l.ts;
      o["text"] = (const char*)l.text;
    });
    d["last"] = devlogLastSeq();
    d["uptimeMs"] = millis();
    return sendJson(r, d);
  }
  if (uri == "/api/security") {
    JsonDocument d;
    AppLock l;
    JsonArray ua = d["users"].to<JsonArray>();
    for (int i = 0; i < MAX_APP_USERS; i++) {
      const UserRec& u = auth.user(i);
      if (!u.used || !u.totpOn) continue;
      JsonObject o = ua.add<JsonObject>();
      o["idx"] = i;
      o["name"] = u.name;
      o["role"] = u.role == ROLE_ADMIN ? "admin" : "operator";
      o["recoveryLeft"] = auth.recoveryLeft(i);
      int devices = 0;
      for (int k = 0; k < 4; k++)
        if (u.devExp[k] > nowEpoch()) devices++;
      o["trustedDevices"] = devices;
      o["me"] = i == c.user;
    }
    JsonArray sa = d["sessions"].to<JsonArray>();
    for (const auto& s : auth.sessions()) {
      JsonObject o = sa.add<JsonObject>();
      o["user"] = auth.user(s.user).name;
      o["ip"] = s.ip;
      o["created"] = s.created;
      o["lastSeen"] = s.lastSeen;
      o["current"] = c.token == s.token;
    }
    d["lockout"] = String(LOCKOUT_ATTEMPTS) + " tries / " + String(LOCKOUT_SEC / 60) + " min";
    return sendJson(r, d);
  }
  if (uri == "/api/system") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    JsonDocument d;
    d["ssid"] = sysCfg.ssid;
    d["ssid2"] = sysCfg.ssid2;
    d["hostname"] = sysCfg.hostname;
    d["tz"] = sysCfg.tz;
    d["ntp"] = sysCfg.ntp;
    d["mqttEnabled"] = sysCfg.mqttEnabled;
    d["mqttHost"] = sysCfg.mqttHost;
    d["mqttPort"] = sysCfg.mqttPort;
    d["mqttUser"] = sysCfg.mqttUser;
    d["mqttBase"] = sysCfg.mqttBase;
    d["syncPanelClock"] = sysCfg.syncPanelClock;
    d["bridgeAllowed"] = sysCfg.wsBridgeAllowed;
    d["loginMode"] = sysCfg.panelLoginMode;  // 0 = PC password, 1 = user PIN
    d["credentialSet"] = sysCfg.pcPassword.length() >= 4;
    d["tgEnabled"] = sysCfg.tgEnabled;
    d["tgTokenSet"] = sysCfg.tgToken.length() > 0;
    d["tgChat"] = sysCfg.tgChat;
    d["tgPerim"] = sysCfg.tgPerim;
    d["tgInterior"] = sysCfg.tgInterior;
    d["tgArm"] = sysCfg.tgArm;
    d["tgAlarm"] = sysCfg.tgAlarm;
    d["tgTrouble"] = sysCfg.tgTrouble;
    return sendJson(r, d);
  }
  return sendErr(r, 404, "Unknown endpoint");
}

// ------------------------------------------------------------------------------------------------
// POST /api/*
// ------------------------------------------------------------------------------------------------
static esp_err_t otaUpload(Ctx& c) {
  if (!isAdmin(c)) return sendErr(c.r, 403, "Admin only");
  String code = header(c.r, "X-TOTP");
  bool ok;
  {
    AppLock l;
    ok = auth.checkTotp(c.user, code.c_str());
  }
  if (!ok) return sendErr(c.r, 403, "Authenticator code required");
  bool fs = header(c.r, "X-Target") == "fs";
  size_t total = c.r->content_len;
  if (total < 1024) return sendErr(c.r, 400, "Empty upload");
  if (!fs && total > 0x1C0000) return sendErr(c.r, 400, "Too large for the app slot (max 1.75 MB). Use firmware.bin, not full-image.bin.");
  if (fs && total != 0x60000) return sendErr(c.r, 400, "Web UI image must be 384 KB (littlefs.bin).");
  if (fs) LittleFS.end();
  if (!Update.begin(total, fs ? U_SPIFFS : U_FLASH)) {
    if (fs) LittleFS.begin();
    return sendErr(c.r, 400, String("Update failed: ") + Update.errorString());
  }
  std::unique_ptr<uint8_t[]> buf(new uint8_t[2048]);
  size_t rem = total;
  while (rem > 0) {
    int n = httpd_req_recv(c.r, (char*)buf.get(), rem < 2048 ? rem : 2048);
    if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (n <= 0 || Update.write(buf.get(), n) != (size_t)n) {
      Update.abort();
      if (fs) LittleFS.begin();
      return sendErr(c.r, 400, "Upload interrupted");
    }
    rem -= n;
  }
  if (!Update.end(true)) {
    if (fs) LittleFS.begin();
    return sendErr(c.r, 400, String("Verify failed: ") + Update.errorString());
  }
  if (!fs) logWeb(WE_OTA, 0, userName(c.user));
  requestReboot(1500);
  return sendOk(c.r);
}

static uint8_t parseGroup(const char* s) {
  if (!strcmp(s, "interior")) return GROUP_INTERIOR;
  if (!strcmp(s, "24h")) return GROUP_24H;
  return GROUP_PERIMETER;
}
static uint8_t parsePolicy(const char* s) {
  if (!strcmp(s, "always")) return POLICY_ALWAYS;
  if (!strcmp(s, "armed")) return POLICY_ARMED;
  if (!strcmp(s, "full")) return POLICY_FULL;
  if (!strcmp(s, "never")) return POLICY_NEVER;
  return POLICY_GROUP_DEFAULT;
}

static esp_err_t setCookieAndSend(httpd_req_t* r, const String& session, const String& device, JsonDocument& d) {
  // Header values must stay alive until the response is sent.
  String sec = g_https ? "; Secure" : "";
  String c1 = "sid=" + session + "; Path=/; HttpOnly; SameSite=Strict" + sec;
  String c2 = "tdev=" + device + "; Path=/api/login; HttpOnly; SameSite=Strict; Max-Age=" + String(TRUSTED_DEVICE_DAYS * 86400UL) + sec;
  httpd_resp_set_hdr(r, "Set-Cookie", c1.c_str());
  if (device.length()) httpd_resp_set_hdr(r, "Set-Cookie", c2.c_str());
  return sendJson(r, d);
}

// CSRF guard. The UI sends X-PF:1 - a header scripts can only set on same-origin
// requests (a cross-site POST can't add it without a CORS preflight we never allow).
// Some reverse proxies drop or rename custom headers, so we also accept the browser's
// Sec-Fetch-Site hint: it is sent automatically, forwarded as a standard header, and
// cannot be forged by a page's script. Both header-name cases are tried because HTTP/2
// lowercases field names on the wire.
static bool csrfOk(httpd_req_t* r) {
  if (header(r, "X-PF") == "1" || header(r, "x-pf") == "1") return true;
  String s = header(r, "Sec-Fetch-Site");
  if (!s.length()) s = header(r, "sec-fetch-site");
  return s == "same-origin" || s == "same-site";
}

static esp_err_t apiPost(httpd_req_t* r) {
  Ctx c;
  c.r = r;
  c.ip = clientIp(r);
  String uri(r->uri);
  if (!csrfOk(r)) return sendErr(r, 403, "Missing request header");

  if (uri == "/api/ota") {
    if (!authenticate(c)) return sendErr(r, 401, "Not signed in");
    return otaUpload(c);
  }

  String body;
  if (!readBody(r, body)) return sendErr(r, 400, "Body too large");
  if (body.length() && deserializeJson(c.body, body)) return sendErr(r, 400, "Bad JSON");

  // ---- unauthenticated endpoints (first-run only) ----
  if (uri == "/api/setup/time") {
    AppLock l;
    if (auth.hasUsers() || clockValid()) return sendErr(r, 409, "Clock already set");
    uint32_t t = c.body["epoch"] | 0UL;
    if (t < 1700000000UL) return sendErr(r, 400, "Bad time");
    struct timeval tv = {(time_t)t, 0};
    settimeofday(&tv, nullptr);
    return sendOk(r);
  }
  if (uri == "/api/setup/wifi") {
    AppLock l;
    if (auth.hasUsers()) return sendErr(r, 409, "Setup already completed");
    if (strcmp(c.body["code"] | "", auth.setupCode()) != 0) return sendErr(r, 403, "Wrong setup code");
    sysCfg.ssid = (const char*)(c.body["ssid"] | "");
    sysCfg.wifiPass = (const char*)(c.body["pass"] | "");
    sysConfigSave();
    requestReboot(1500);
    return sendOk(r);
  }
  if (uri == "/api/setup/admin") {
    String secret, err;
    bool ok;
    {
      AppLock l;
      ok = auth.setupCreateAdmin(c.body["code"] | "", c.body["user"] | "", c.body["pass"] | "", c.body["pin"] | "", secret, err);
    }
    if (!ok) return sendErr(r, 400, err);
    JsonDocument d;
    d["secret"] = secret;
    d["uri"] = Auth::otpauthUri(c.body["user"] | "", secret, "ParadoxPanel");
    d["idx"] = auth.pendingSetupUser();
    return sendJson(r, d);
  }
  if (uri == "/api/setup/confirm") {
    std::vector<String> codes;
    String err;
    bool ok;
    int idx;
    {
      AppLock l;
      if (auth.hasUsers()) return sendErr(r, 409, "Setup already completed");
      idx = auth.pendingSetupUser();
      ok = auth.confirmTotp(idx, codeVal(c.body["code"]), codes, err);
    }
    if (!ok) return sendErr(r, 400, err);
    JsonDocument d;
    JsonArray a = d["recovery"].to<JsonArray>();
    for (auto& s : codes) a.add(s);
    logWeb(WE_CONFIG, 1, userName(idx));
    return sendJson(r, d);
  }
  if (uri == "/api/login") {
    String out;
    LoginResult res;
    String dev = cookie(r, "tdev");
    {
      AppLock l;
      res = auth.loginPassword(c.body["user"] | "", c.body["pass"] | "", c.ip.c_str(), dev.c_str(), out);
    }
    String who = c.body["user"] | "";
    JsonDocument d;
    switch (res) {
      case LoginResult::NeedTotp:
        d["next"] = "totp";
        d["ticket"] = out;
        return sendJson(r, d);
      case LoginResult::LoggedIn:
        d["ok"] = true;
        logWeb(WE_LOGIN, 1, who);
        return setCookieAndSend(r, out, "", d);
      case LoginResult::Locked:
        logWeb(WE_LOCKOUT, 0, who);
        return sendErr(r, 423, "Too many attempts. Locked for 15 minutes.");
      default:
        logWeb(WE_LOGIN_FAIL, 0, who);
        return sendErr(r, 401, "Wrong username or password");
    }
  }
  if (uri == "/api/login/2fa") {
    String session, device, err;
    bool ok;
    {
      AppLock l;
      ok = auth.loginSecondFactor(c.body["ticket"] | "", String(c.body["code"].as<String>()).c_str(), c.body["recovery"] | false, c.body["trust"] | false,
                                  c.ip.c_str(), session, device, err);
    }
    if (!ok) return sendErr(r, 401, err);
    int u;
    {
      AppLock l;
      u = auth.validate(session.c_str(), c.ip.c_str());
    }
    logWeb(WE_LOGIN, 0, userName(u));
    JsonDocument d;
    d["ok"] = true;
    return setCookieAndSend(r, session, device, d);
  }

  // ---- authenticated endpoints ----
  if (!authenticate(c)) return sendErr(r, 401, "Not signed in");
  String who = userName(c.user);

  if (uri == "/api/logout") {
    {
      AppLock l;
      auth.logout(c.token.c_str());
    }
    httpd_resp_set_hdr(r, "Set-Cookie", "sid=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return sendOk(r);
  }

  if (uri == "/api/arm") {
    if (!requirePin(c)) return ESP_OK;
    int p = c.body["partition"] | 1;
    String mode = c.body["mode"] | "";
    uint8_t act = mode == "full" ? px::ACT_FULL_ARM : mode == "stay" ? px::ACT_STAY_ARM : mode == "sleep" ? px::ACT_SLEEP_ARM
                  : mode == "force" ? px::ACT_FORCE_ARM : (mode == "disarm" || mode == "disarmed") ? px::ACT_DISARM : 0;
    if (!act) return sendErr(r, 400, "Unknown mode");
    if (p < 1 || p > MAX_PARTITIONS) return sendErr(r, 400, "Bad partition");
    logWeb(WE_COMMAND, act, who, p);
    return sendCmdResult(r, panel.submitActionSync(act, p - 1, 1, 3200));
  }
  if (uri == "/api/bypass") {
    if (!requirePin(c)) return ESP_OK;
    int z = c.body["zone"] | 0;
    {
      AppLock l;
      if (z < 1 || z > MAX_ZONES || !panel.zone(z - 1).bypassable) return sendErr(r, 400, "Zone cannot be bypassed");
    }
    logWeb(WE_COMMAND, px::ACT_BYPASS_TOGGLE, who, 0, z);
    return sendCmdResult(r, panel.submitActionSync(px::ACT_BYPASS_TOGGLE, z - 1, 0, 2000));
  }
  if (uri == "/api/clear-memory") {
    if (!requirePin(c)) return ESP_OK;
    int p = c.body["partition"] | 1;
    if (p < 1 || p > MAX_PARTITIONS) return sendErr(r, 400, "Bad partition");
    logWeb(WE_COMMAND, px::ACT_CLEAR_ALARM_MEMORY, who, p);
    return sendCmdResult(r, panel.submitActionSync(px::ACT_CLEAR_ALARM_MEMORY, p - 1, 1, 3200));
  }
  if (uri == "/api/pgm") {
    if (!requirePin(c)) return ESP_OK;
    int id = c.body["pgm"] | 0;
    bool on = c.body["on"] | false;
    if (id < 1 || id > MAX_PGMS) return sendErr(r, 400, "Unknown output");
    uint8_t act = on ? px::ACT_PGM_ON : px::ACT_PGM_OFF;
    logWeb(WE_COMMAND, act, who);
    Panel::CmdResult res = panel.submitActionSync(act, id - 1, 1, 3200);
    if (res == Panel::CmdResult::Accepted && on) {
      AppLock l;
      const PgmCfg& pc = appCfg.pgms[id - 1];
      if (pc.pulse) requestPgmPulse(id, pc.pulseSec);
    }
    return sendCmdResult(r, res);
  }
  if (uri == "/api/panel/reconnect") {
    if (!requirePin(c)) return ESP_OK;
    panel.reconnect();
    return sendOk(r);
  }
  if (uri == "/api/panel/reload") {
    panel.reloadLabels();
    return sendOk(r);
  }
  if (uri == "/api/panel/release") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    if (!requirePin(c)) return ESP_OK;
    int minutes = c.body["minutes"] | 15;
    if (minutes < 1 || minutes > 120) minutes = 15;
    panel.release(minutes);
    extern void bridgeAllow(const String& ip);
    bridgeAllow(c.ip);
    logWeb(WE_RELEASE, minutes, who);
    JsonDocument d;
    d["ok"] = true;
    d["bridgePort"] = 23;
    d["minutes"] = minutes;
    return sendJson(r, d);
  }
  if (uri == "/api/log/clear") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    devlogClear();
    return sendOk(r);
  }
  if (uri == "/api/system/reboot") {
    if (!requirePin(c)) return ESP_OK;
    logWeb(WE_REBOOT, 0, who);
    requestReboot(1000);
    return sendOk(r);
  }

  // ---- configuration (admin) ----
  if (uri.startsWith("/api/config/")) {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    AppLock l;
    int id = c.body["id"] | 0;
    if (uri == "/api/config/zone") {
      if (id < 1 || id > MAX_ZONES) return sendErr(r, 400, "Bad zone");
      ZoneCfg& z = appCfg.zones[id - 1];
      if (c.body["name"].is<const char*>()) z.name = String((const char*)c.body["name"]).substring(0, 24);
      if (c.body["room"].is<const char*>()) z.room = String((const char*)c.body["room"]).substring(0, 24);
      if (c.body["group"].is<const char*>()) z.group = parseGroup(c.body["group"]);
      if (c.body["home"].is<bool>()) z.home = c.body["home"];
      if (c.body["policy"].is<const char*>()) z.policy = parsePolicy(c.body["policy"]);
    } else if (uri == "/api/config/partition") {
      if (id < 1 || id > MAX_PARTITIONS) return sendErr(r, 400, "Bad partition");
      appCfg.partName[id - 1] = String((const char*)(c.body["name"] | "")).substring(0, 24);
    } else if (uri == "/api/config/pgm") {
      if (id < 1 || id > MAX_PGMS) return sendErr(r, 400, "Bad output");
      PgmCfg& p = appCfg.pgms[id - 1];
      if (c.body["name"].is<const char*>()) p.name = String((const char*)c.body["name"]).substring(0, 24);
      if (c.body["pulse"].is<bool>()) p.pulse = c.body["pulse"];
      if (c.body["pulseSec"].is<int>()) p.pulseSec = constrain((int)c.body["pulseSec"], 1, 60);
      if (c.body["show"].is<bool>()) p.show = c.body["show"];
    } else {
      return sendErr(r, 404, "Unknown endpoint");
    }
    appConfigSave();
    g_cfgVersion++;
    return sendOk(r);
  }
  if (uri == "/api/system") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    if (!requirePin(c)) return ESP_OK;
    JsonObjectConst b = c.body.as<JsonObjectConst>();
    bool reboot = false;
    if (b["ssid"].is<const char*>() && String((const char*)b["ssid"]) != sysCfg.ssid) { sysCfg.ssid = (const char*)b["ssid"]; reboot = true; }
    if (b["wifiPass"].is<const char*>() && strlen(b["wifiPass"])) { sysCfg.wifiPass = (const char*)b["wifiPass"]; reboot = true; }
    if (b["ssid2"].is<const char*>() && String((const char*)b["ssid2"]) != sysCfg.ssid2) { sysCfg.ssid2 = (const char*)b["ssid2"]; reboot = true; }
    if (b["wifiPass2"].is<const char*>() && strlen(b["wifiPass2"])) { sysCfg.wifiPass2 = (const char*)b["wifiPass2"]; reboot = true; }
    if (b["hostname"].is<const char*>()) sysCfg.hostname = (const char*)b["hostname"];
    if (b["tz"].is<const char*>()) sysCfg.tz = (const char*)b["tz"];
    if (b["ntp"].is<const char*>()) sysCfg.ntp = (const char*)b["ntp"];
    if (b["mqttEnabled"].is<bool>()) sysCfg.mqttEnabled = b["mqttEnabled"];
    if (b["mqttHost"].is<const char*>()) sysCfg.mqttHost = (const char*)b["mqttHost"];
    if (b["mqttPort"].is<int>()) sysCfg.mqttPort = b["mqttPort"];
    if (b["mqttUser"].is<const char*>()) sysCfg.mqttUser = (const char*)b["mqttUser"];
    if (b["mqttPass"].is<const char*>() && strlen(b["mqttPass"])) sysCfg.mqttPass = (const char*)b["mqttPass"];
    if (b["mqttBase"].is<const char*>()) sysCfg.mqttBase = (const char*)b["mqttBase"];
    if (b["syncPanelClock"].is<bool>()) sysCfg.syncPanelClock = b["syncPanelClock"];
    if (b["bridgeAllowed"].is<bool>()) sysCfg.wsBridgeAllowed = b["bridgeAllowed"];
    if (b["tgEnabled"].is<bool>()) sysCfg.tgEnabled = b["tgEnabled"];
    if (b["tgToken"].is<const char*>() && strlen(b["tgToken"])) sysCfg.tgToken = (const char*)b["tgToken"];
    if (b["tgChat"].is<const char*>()) sysCfg.tgChat = (const char*)b["tgChat"];
    if (b["tgPerim"].is<int>()) sysCfg.tgPerim = (uint8_t)min(2, max(0, (int)b["tgPerim"]));
    if (b["tgInterior"].is<int>()) sysCfg.tgInterior = (uint8_t)min(2, max(0, (int)b["tgInterior"]));
    if (b["tgArm"].is<bool>()) sysCfg.tgArm = b["tgArm"];
    if (b["tgAlarm"].is<bool>()) sysCfg.tgAlarm = b["tgAlarm"];
    if (b["tgTrouble"].is<bool>()) sysCfg.tgTrouble = b["tgTrouble"];
    bool credChanged = false;
    if (b["loginMode"].is<int>()) { uint8_t m = (int)b["loginMode"]; if (m > 2) m = 0; if (m != sysCfg.panelLoginMode) { sysCfg.panelLoginMode = m; credChanged = true; } }
    if (b["pcPassword"].is<const char*>() && strlen(b["pcPassword"])) {
      const char* pw = b["pcPassword"];
      size_t len = strlen(pw);
      uint16_t v;
      if (sysCfg.panelLoginMode == 0) {
        if (!px::parsePcPassword(pw, &v) || len != 4) return sendErr(r, 400, "PC password: 4 hex digits");
      } else if (sysCfg.panelLoginMode == 1) {
        if (len != 4 && len != 6) return sendErr(r, 400, "User PIN: 4 or 6 digits");
        for (size_t i = 0; i < len; i++) if (pw[i] < '0' || pw[i] > '9') return sendErr(r, 400, "User PIN: digits only");
      } else {  // auto: a 4-digit value usable as either (hex ok)
        if (len != 4) return sendErr(r, 400, "Auto mode: enter a 4-digit code");
        if (!px::parsePcPassword(pw, &v)) return sendErr(r, 400, "Auto mode: 0-9 or A-F only");
      }
      sysCfg.pcPassword = pw;
      credChanged = true;
    }
    if (credChanged) {
      AppLock l;
      panel.setCredential(sysCfg.panelLoginMode, sysCfg.pcPassword.c_str());
      panel.reconnect();
    }
    sysConfigSave();
    setenv("TZ", sysCfg.tz.c_str(), 1);
    tzset();
    logWeb(WE_CONFIG, 2, who);
    if (reboot) requestReboot(1500);
    JsonDocument d;
    d["ok"] = true;
    d["reboot"] = reboot;
    return sendJson(r, d);
  }
  if (uri == "/api/telegram/test") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    String token = (c.body["token"].is<const char*>() && strlen(c.body["token"])) ? String((const char*)c.body["token"]) : sysCfg.tgToken;
    String chat = (c.body["chat"].is<const char*>() && strlen(c.body["chat"])) ? String((const char*)c.body["chat"]) : sysCfg.tgChat;
    String err;
    if (!telegramSend(token, chat, "\xE2\x9C\x85 Test message from " + sysCfg.hostname, err))
      return sendErr(r, 502, err.length() ? err : "Send failed");
    return sendOk(r);
  }

  // ---- security ----
  if (uri == "/api/security/logout-all") {
    AppLock l;
    auth.logoutAll(isAdmin(c) && (c.body["everyone"] | false) ? -1 : c.user);
    return sendOk(r);
  }
  if (uri == "/api/security/forget-devices") {
    AppLock l;
    auth.forgetDevices(c.user);
    return sendOk(r);
  }
  if (uri == "/api/security/recovery") {
    if (!requirePin(c)) return ESP_OK;
    std::vector<String> codes;
    {
      AppLock l;
      auth.regenerateRecovery(c.user, codes);
    }
    JsonDocument d;
    JsonArray a = d["recovery"].to<JsonArray>();
    for (auto& s : codes) a.add(s);
    return sendJson(r, d);
  }
  if (uri == "/api/security/password") {
    String err;
    AppLock l;
    if (!auth.changePassword(c.user, c.body["old"] | "", c.body["new"] | "", err)) return sendErr(r, 400, err);
    return sendOk(r);
  }
  if (uri == "/api/security/pin") {
    if (!requirePin(c)) return ESP_OK;
    String err;
    AppLock l;
    if (!auth.changePin(c.user, c.body["newPin"] | "", err)) return sendErr(r, 400, err);
    return sendOk(r);
  }
  if (uri == "/api/users/add") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    if (!requirePin(c)) return ESP_OK;
    String secret, err;
    int idx;
    AppLock l;
    String role = c.body["role"] | "operator";
    if (!auth.addUser(c.body["user"] | "", c.body["pass"] | "", c.body["userPin"] | "", role == "admin" ? ROLE_ADMIN : ROLE_OPERATOR,
                      secret, idx, err))
      return sendErr(r, 400, err);
    JsonDocument d;
    d["secret"] = secret;
    d["uri"] = Auth::otpauthUri(c.body["user"] | "", secret, "ParadoxPanel");
    d["idx"] = idx;
    return sendJson(r, d);
  }
  if (uri == "/api/users/confirm") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    std::vector<String> codes;
    String err;
    AppLock l;
    if (!auth.confirmTotp(c.body["idx"] | -1, codeVal(c.body["code"]), codes, err)) return sendErr(r, 400, err);
    JsonDocument d;
    JsonArray a = d["recovery"].to<JsonArray>();
    for (auto& s : codes) a.add(s);
    return sendJson(r, d);
  }
  if (uri == "/api/users/delete") {
    if (!isAdmin(c)) return sendErr(r, 403, "Admin only");
    if (!requirePin(c)) return ESP_OK;
    String err;
    AppLock l;
    if (!auth.deleteUser(c.body["idx"] | -1, err)) return sendErr(r, 400, err);
    return sendOk(r);
  }
  return sendErr(r, 404, "Unknown endpoint");
}

// ------------------------------------------------------------------------------------------------
// Server start
// ------------------------------------------------------------------------------------------------
static String readFile(const char* p) {
  if (!fsExists(p)) return "";
  File f = LittleFS.open(p, "r");
  if (!f) return "";
  String s = f.readString();
  f.close();
  return s;
}

void webBegin() {
  httpd_handle_t h = nullptr;
  esp_err_t err = ESP_FAIL;
#if WEB_HTTPS
  g_cert = readFile("/cert/cert.pem");
  g_key = readFile("/cert/key.pem");
  if (g_cert.length() && g_key.length()) {
    httpd_ssl_config_t cfg = HTTPD_SSL_CONFIG_DEFAULT();
#if ESP_IDF_VERSION_MAJOR >= 5
    cfg.servercert = (const uint8_t*)g_cert.c_str();
    cfg.servercert_len = g_cert.length() + 1;
#else
    cfg.cacert_pem = (const uint8_t*)g_cert.c_str();
    cfg.cacert_len = g_cert.length() + 1;
#endif
    cfg.prvtkey_pem = (const uint8_t*)g_key.c_str();
    cfg.prvtkey_len = g_key.length() + 1;
    cfg.httpd.max_open_sockets = 4;
    cfg.httpd.lru_purge_enable = true;
    cfg.httpd.max_uri_handlers = 8;
    cfg.httpd.stack_size = 12288;
    cfg.httpd.uri_match_fn = httpd_uri_match_wildcard;
    err = httpd_ssl_start(&h, &cfg);
    g_https = err == ESP_OK;
  }
#endif
  if (!g_https) {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 6;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 8;
    cfg.stack_size = 10240;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    err = httpd_start(&h, &cfg);
  }
  if (err != ESP_OK) {
    devlog("Web: server failed to start (%d)", err);
    return;
  }
  srv = h;
  devlog("Web: %s server started%s", g_https ? "HTTPS" : "HTTP", g_https ? "" : (g_cert.length() ? " (HTTPS failed to start)" : " (no certificate in /cert)"));
#ifdef CONFIG_HTTPD_WS_SUPPORT
  httpd_uri_t ws = {};
  ws.uri = "/ws";
  ws.method = HTTP_GET;
  ws.handler = wsHandler;
  ws.is_websocket = true;
  httpd_register_uri_handler(srv, &ws);
#endif
  httpd_uri_t ag = {};
  ag.uri = "/api/*";
  ag.method = HTTP_GET;
  ag.handler = apiGet;
  httpd_register_uri_handler(srv, &ag);
  httpd_uri_t ap = {};
  ap.uri = "/api/*";
  ap.method = HTTP_POST;
  ap.handler = apiPost;
  httpd_register_uri_handler(srv, &ap);
  httpd_uri_t st = {};
  st.uri = "/*";
  st.method = HTTP_GET;
  st.handler = staticHandler;
  httpd_register_uri_handler(srv, &st);
}
