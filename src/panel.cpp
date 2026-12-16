#include "panel.h"

#include "devlog.h"

#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

Panel panel;

static SemaphoreHandle_t g_lock = nullptr;
void appLockInit() { g_lock = xSemaphoreCreateRecursiveMutex(); }
AppLock::AppLock() { xSemaphoreTakeRecursive(g_lock, portMAX_DELAY); }
AppLock::~AppLock() { xSemaphoreGiveRecursive(g_lock); }

const char* linkStateName(LinkState s) {
  switch (s) {
    case LinkState::Released: return "released";
    case LinkState::Disconnected: return "disconnected";
    case LinkState::Initiating: return "initiating";
    case LinkState::Starting: return "starting";
    case LinkState::LoggingIn: return "logging_in";
    case LinkState::LoadingLabels: return "loading_labels";
    case LinkState::Online: return "online";
    case LinkState::AuthFailed: return "auth_failed";
  }
  return "?";
}

// EEPROM map (SP/MG), from PAI spectra_magellan/panel.py mem_map
static constexpr uint16_t EE_ZONE_LABELS = 0x010;   // 32 x 16
static constexpr uint16_t EE_PGM_LABELS = 0x210;    // 16 x 16
static constexpr uint16_t EE_PART_LABELS = 0x310;   // 2 x 16
static constexpr uint16_t EE_USER_LABELS = 0x330;   // 32 x 16
static constexpr uint16_t EE_ZONE_DEFS = 0x730;     // 32 x 3

void Panel::begin(HardwareSerial* port, uint8_t loginMode, const char* credential) {
  port_ = port;
  if (!cmdSem_) cmdSem_ = xSemaphoreCreateBinary();
  if (!cmdMutex_) cmdMutex_ = xSemaphoreCreateMutex();
  setCredential(loginMode, credential);
  port_->setRxBufferSize(512);  // must precede begin()
  port_->begin(PANEL_BAUD, SERIAL_8N1, PANEL_RX_PIN, PANEL_TX_PIN);
  for (int i = 0; i < MAX_PARTITIONS; i++) snprintf(parts_[i].label, sizeof(parts_[i].label), "Partition %d", i + 1);
  for (int i = 0; i < MAX_ZONES; i++) snprintf(zones_[i].label, sizeof(zones_[i].label), "Zone %d", i + 1);
  for (int i = 0; i < MAX_PGMS; i++) snprintf(pgms_[i].label, sizeof(pgms_[i].label), "Output %d", i + 1);
  reconnectAtMs_ = millis() + 1000;
  devlog("Panel: UART2 %d baud 8N1, RX GPIO%d, TX GPIO%d", PANEL_BAUD, PANEL_RX_PIN, PANEL_TX_PIN);
}

static const char* reqName(uint8_t kind) {
  static const char* N[] = {"Initiate", "Start", "Login", "EEPROM read", "Status read", "Action", "Set time", "Close"};
  return kind < 8 ? N[kind] : "?";
}

// Bytes that never formed a valid 37-byte frame: typical of swapped Tx/Rx, wrong baud rate or noise
void Panel::reportJunk(bool force) {
  if (stats_.discardedBytes == junkSince_) return;
  if (!force && millis() - junkReportMs_ < 10000) return;
  char hex[16 * 3 + 1] = "";
  for (int i = 0; i < junkLen_; i++) snprintf(hex + i * 3, 4, "%02X ", junk_[i]);
  devlog("Panel: %lu byte(s) without a valid frame (bad checksum / out of sync). First: %s",
         (unsigned long)(stats_.discardedBytes - junkSince_), hex);
  junkSince_ = stats_.discardedBytes;
  junkLen_ = 0;
  junkReportMs_ = millis();
}

void Panel::setCredential(uint8_t loginMode, const char* value) {
  loginMode_ = loginMode;
  strncpy(cred_, value ? value : "", sizeof(cred_) - 1);
  cred_[sizeof(cred_) - 1] = 0;
  uint16_t v = 0;
  if (px::parsePcPassword(value, &v)) pcPassword_ = v;  // also kept for PC-password mode
}

const PacketRec& Panel::packet(int newestIndex) const {
  int idx = (pktHead_ - 1 - newestIndex + PACKET_RING_SIZE * 2) % PACKET_RING_SIZE;
  return pkts_[idx];
}

void Panel::logPacket(const uint8_t* f, bool tx) {
  PacketRec& p = pkts_[pktHead_];
  p.ms = millis();
  p.epoch = (uint32_t)time(nullptr);
  p.tx = tx;
  memcpy(p.data, f, px::FRAME);
  pktHead_ = (pktHead_ + 1) % PACKET_RING_SIZE;
  if (pktCount_ < PACKET_RING_SIZE) pktCount_++;

  uint32_t minute = millis() / 60000;
  if (minute != stats_.minuteStamp) {
    for (uint32_t m = stats_.minuteStamp + 1; m <= minute && m <= stats_.minuteStamp + 30; m++) stats_.perMinute[m % 30] = 0;
    stats_.minuteStamp = minute;
  }
  stats_.perMinute[minute % 30]++;
}

void Panel::send(const Req& r) {
  port_->write(r.frame, px::FRAME);
  port_->flush();
  logPacket(r.frame, true);
  stats_.tx++;
  cur_ = r;
  inFlight_ = true;
  sentMs_ = millis();
}

void Panel::enqueue(const Req& r, bool front) {
  if (qCount_ >= QN) return;
  if (front) {
    qHead_ = (qHead_ - 1 + QN) % QN;
    q_[qHead_] = r;
  } else {
    q_[(qHead_ + qCount_) % QN] = r;
  }
  qCount_++;
}

void Panel::startSession() {
  qCount_ = 0;
  inFlight_ = false;
  rxLen_ = 0;
  state_ = LinkState::Initiating;
  if (handshakeFails_ < 3 || handshakeFails_ % 12 == 0)
    devlog("Panel: sending Initiate communication (attempt %lu, %lu bytes received so far)", (unsigned long)handshakeFails_ + 1,
           (unsigned long)stats_.rxBytes);
  Req r{};
  r.kind = RQ_INITIATE;
  r.retries = 1;
  px::buildInitiate(r.frame);
  enqueue(r, true);
  bump();
}

void Panel::dropSession(bool countRelogin) {
  qCount_ = 0;
  inFlight_ = false;
  if (countRelogin) stats_.relogins++;
  if (state_ == LinkState::Online) devlog("Panel: session lost, reconnecting in %d s", PANEL_RECONNECT_DELAY_MS / 1000);
  if (state_ != LinkState::Released && state_ != LinkState::AuthFailed) state_ = LinkState::Disconnected;
  reconnectAtMs_ = millis() + PANEL_RECONNECT_DELAY_MS;
  bump();
}

void Panel::queueLabelReads() {
  pendingLabelReads_ = 0;
  auto add = [&](uint16_t a) {
    Req r{};
    r.kind = RQ_EEPROM;
    r.addr = a;
    r.retries = 2;
    px::buildReadEeprom(r.frame, a);
    enqueue(r, false);
    pendingLabelReads_++;
  };
  for (uint16_t a = EE_ZONE_LABELS; a < EE_PGM_LABELS; a += 32) add(a);
  for (uint16_t a = EE_PGM_LABELS; a < EE_PART_LABELS; a += 32) add(a);
  add(EE_PART_LABELS);
  for (uint16_t a = EE_USER_LABELS; a < EE_USER_LABELS + 32 * 16; a += 32) add(a);
  for (uint16_t a = EE_ZONE_DEFS; a < EE_ZONE_DEFS + 96; a += 32) add(a);
  state_ = LinkState::LoadingLabels;
  bump();
}

static void label16(const uint8_t* src, char* dst) {
  int n = 0;
  for (int i = 0; i < 16; i++) {
    uint8_t c = src[i];
    dst[n++] = (c >= 32 && c < 127) ? (char)c : (c == 0 ? ' ' : '?');
  }
  while (n > 0 && dst[n - 1] == ' ') n--;
  dst[n] = 0;
}

void Panel::handleEeprom(uint16_t addr, const uint8_t* d) {
  if (addr >= EE_ZONE_LABELS && addr < EE_PGM_LABELS) {
    int i = (addr - EE_ZONE_LABELS) / 16;
    for (int k = 0; k < 2 && i + k < MAX_ZONES; k++) label16(d + 16 * k, zones_[i + k].label);
  } else if (addr >= EE_PGM_LABELS && addr < EE_PART_LABELS) {
    int i = (addr - EE_PGM_LABELS) / 16;
    for (int k = 0; k < 2 && i + k < MAX_PGMS; k++) label16(d + 16 * k, pgms_[i + k].label);
  } else if (addr == EE_PART_LABELS) {
    label16(d, parts_[0].label);
    label16(d + 16, parts_[1].label);
  } else if (addr >= EE_USER_LABELS && addr < EE_USER_LABELS + 32 * 16) {
    int i = (addr - EE_USER_LABELS) / 16;
    for (int k = 0; k < 2 && i + k < MAX_USERS_PANEL; k++) label16(d + 16 * k, users_[i + k]);
  } else if (addr >= EE_ZONE_DEFS && addr < EE_ZONE_DEFS + 96) {
    int off = addr - EE_ZONE_DEFS;
    for (int i = 0; i < 32; i++) {
      int pos = off + i;
      int z = pos / 3;
      if (z >= MAX_ZONES) break;
      switch (pos % 3) {
        case 0: zones_[z].definition = d[i]; break;
        case 1: rawZonePart_[z] = d[i]; break;
        case 2: zones_[z].bypassable = d[i] & 0x40; break;
      }
    }
  }
  if (pendingLabelReads_ > 0 && --pendingLabelReads_ == 0) {
    // The SP/MG partition byte's base is not documented; treat it as 0-based if any enabled zone uses 0.
    zeroBasedPart_ = false;
    for (int z = 0; z < MAX_ZONES; z++)
      if (zones_[z].enabled() && rawZonePart_[z] == 0) zeroBasedPart_ = true;
    for (int z = 0; z < MAX_ZONES; z++) {
      int p = rawZonePart_[z] + (zeroBasedPart_ ? 1 : 0);
      zones_[z].partition = (p >= 1 && p <= MAX_PARTITIONS) ? p : 1;
    }
    labelsLoaded_ = true;
    {
      int en = 0;
      for (int z = 0; z < MAX_ZONES; z++) en += zones_[z].enabled();
      devlog("Panel: online. %d zones enabled, partition byte base %d", en, zeroBasedPart_ ? 0 : 1);
    }
    labelsEpoch_ = (uint32_t)time(nullptr);
    state_ = LinkState::Online;
    stats_.sessionStartMs = millis();
  }
  bump();
}

void Panel::applyStatus(uint8_t block, const uint8_t* d) {
  px::parseStatusBlock(block, d, &snap_);
  switch (block) {
    case 0:
      for (int z = 0; z < MAX_ZONES; z++) {
        zones_[z].open = snap_.zoneOpen >> z & 1;
        zones_[z].tamper = snap_.zoneTamper >> z & 1;
        zones_[z].fire = snap_.zoneFire >> z & 1;
      }
      break;
    case 1:
      for (int p = 0; p < MAX_PARTITIONS; p++) parts_[p].st = snap_.part[p];
      for (int z = 0; z < MAX_ZONES; z++) {
        zones_[z].lowBattery = snap_.zoneLowBattery >> z & 1;
        zones_[z].supervision = snap_.zoneSupervision >> z & 1;
      }
      break;
    case 2:
      for (int z = 0; z < MAX_ZONES; z++) {
        uint8_t s = snap_.zoneStatus[z];
        zones_[z].wasInAlarm = s & 0x80;
        zones_[z].alarm = s & 0x40;
        zones_[z].bypassed = s & 0x08;
      }
      break;
    case 7:
      for (int i = 0; i < MAX_PGMS; i++) pgms_[i].on = snap_.pgmOn >> i & 1;
      break;
  }
  bump();
}

void Panel::handleFrame(const uint8_t* f) {
  // Our own request coming back means Tx and Rx are connected together somewhere
  if (inFlight_ && memcmp(f, cur_.frame, px::FRAME) == 0) {
    static uint32_t lastEchoLog = 0;
    if (!lastEchoLog || millis() - lastEchoLog > 30000) {
      devlog("Panel: received our own %s request back (echo). Tx and Rx are shorted together or both on the same J1 pin.", reqName(cur_.kind));
      lastEchoLog = millis();
    }
    return;
  }
  stats_.rx++;
  stats_.lastRxMs = millis();
  logPacket(f, false);

  bool afterLogin = inFlight_ && cur_.kind == RQ_LOGIN;
  px::ReplyType t = px::classify(f, afterLogin);

  if (t == px::R_EVENT) {
    px::LiveEvent ev;
    px::parseEvent(f, &ev);
    if ((ev.major == 0 || ev.major == 1) && ev.minor >= 1 && ev.minor <= MAX_ZONES) {
      zones_[ev.minor - 1].open = ev.major == 1;
      bump();
    }
    if (eventCb_) eventCb_(ev);
    nextPollMs_ = 0;  // refresh status soon after any event
    return;
  }
  if (!inFlight_) return;

  bool done = false, ok = false;
  switch (cur_.kind) {
    case RQ_INITIATE:
      if (t == px::R_INITIATE) {
        px::parseInitiate(f, &id_);
        handshakeFails_ = 0;
        devlog("Panel: answered! %s (label '%s') firmware %u.%02u build %u", px::productName(id_.productId), id_.model, id_.fwVersion,
               id_.fwRevision, id_.fwBuild);
        Req r{};
        r.kind = RQ_START;
        r.retries = 1;
        px::buildStart(r.frame, effectiveMethod() == 1 ? 0x05 : 0x01);
        enqueue(r, true);
        state_ = LinkState::Starting;
        done = ok = true;
      }
      break;
    case RQ_START:
      if (t == px::R_START) {
        memcpy(startReply_, f, px::FRAME);
        px::parseStart(f, &id_);
        devlog("Panel: start reply, product %s, panel id %04X", px::productName(id_.productId), id_.panelId);
        Req r{};
        r.kind = RQ_LOGIN;
        r.retries = 0;
        if (effectiveMethod() == 1) px::buildInitializeUserCode(r.frame, startReply_, cred_);
        else px::buildInitialize(r.frame, startReply_, pcPassword_);
        enqueue(r, true);
        state_ = LinkState::LoggingIn;
        devlog("Panel: logging in with %s%s", effectiveMethod() == 1 ? "user PIN" : "PC password", loginMode_ == 2 ? " (auto)" : "");
        done = ok = true;
      }
      break;
    case RQ_LOGIN:
      if (t == px::R_LOGIN_OK) {
        done = ok = true;
        autoFails_ = 0;
        if (loginMode_ == 2) devlog("Panel: %s login works - staying on it", activeMethod_ == 1 ? "user-PIN" : "PC-password");
        devlog("Panel: login accepted%s", labelsLoaded_ ? "" : ", loading names and zone definitions");
        if (!labelsLoaded_) queueLabelReads();
        else { state_ = LinkState::Online; stats_.sessionStartMs = millis(); }
      } else if (t == px::R_ERROR) {
        done = true;
        stats_.lastError = f[2];
        inFlight_ = false;
        qCount_ = 0;
        if (loginMode_ == 2) {
          activeMethod_ ^= 1;              // try the other method next
          autoFails_++;
          bool bothTried = autoFails_ >= 2;
          reconnectAtMs_ = millis() + (bothTried ? 60000 : 2000);
          state_ = bothTried ? LinkState::AuthFailed : LinkState::Disconnected;
          devlog("Panel: %s login rejected (0x%02X %s)%s", effectiveMethod() == 1 ? "PC-password" : "user-PIN", f[2], px::errorText(f[2]),
                 bothTried ? ". Both methods failed - check the code. Retrying in 60 s" : ". Trying the other method...");
          if (bothTried) autoFails_ = 0;
        } else {
          devlog("Panel: login rejected (0x%02X %s) in %s mode. Try the other login mode in Settings > System. Retrying in 60 s",
                 f[2], px::errorText(f[2]), loginMode_ == 1 ? "user PIN" : "PC password");
          state_ = LinkState::AuthFailed;
          reconnectAtMs_ = millis() + 60000;
        }
        bump();
        return;
      }
      break;
    case RQ_EEPROM:
      if (t == px::R_EEPROM && ((uint16_t)f[2] << 8 | f[3]) == cur_.addr) {
        handleEeprom(cur_.addr, f + 4);
        done = ok = true;
      }
      break;
    case RQ_STATUS:
      if (t == px::R_STATUS && f[3] == (cur_.addr & 0xFF)) {
        applyStatus(f[3], f + 4);
        done = ok = true;
      }
      break;
    case RQ_ACTION:
      if (t == px::R_ACTION) done = ok = true;
      break;
    case RQ_SETTIME:
      if (t == px::R_SETTIME) done = ok = true;
      break;
    case RQ_CLOSE:
      done = true;
      break;
  }
  if (!done && t == px::R_ERROR) {
    done = true;
    stats_.errors++;
    stats_.lastError = f[2];
    devlog("Panel: error reply to %s: 0x%02X %s", reqName(cur_.kind), f[2], px::errorText(f[2]));
    if (f[2] == 0x10) {  // panel not connected: session expired
      inFlight_ = false;
      if (cur_.kind == RQ_ACTION) signalCmd(false);
      dropSession(true);
      return;
    }
  }
  if (!done) return;

  uint32_t dt = millis() - sentMs_;
  stats_.respTotalMs += dt;
  stats_.respCount++;
  consecutiveTimeouts_ = 0;
  inFlight_ = false;
  if (cur_.kind == RQ_ACTION) {
    if (cmdCb_) cmdCb_(ok, cur_.action, cur_.arg);
    signalCmd(ok);
    nextPollMs_ = 0;
    pollIdx_ = 1;  // partitions first
  }
}

void Panel::signalCmd(bool ok) {
  if (cmdPending_ && cur_.action == cmdAction_ && cur_.arg == cmdArg_) {
    cmdOk_ = ok;
    cmdPending_ = false;
    if (cmdSem_) xSemaphoreGive(cmdSem_);
  }
}

Panel::CmdResult Panel::submitActionSync(uint8_t action, uint8_t arg, uint8_t retries, uint32_t timeoutMs) {
  if (!cmdMutex_ || xSemaphoreTake(cmdMutex_, pdMS_TO_TICKS(3000)) != pdTRUE) return CmdResult::NotSent;
  bool sent = false;
  {
    AppLock l;
    if (state_ == LinkState::Online) {
      xSemaphoreTake(cmdSem_, 0);  // drop any stale signal
      cmdAction_ = action;
      cmdArg_ = arg;
      cmdOk_ = false;
      cmdPending_ = true;
      Req r{};
      r.kind = RQ_ACTION;
      r.retries = retries;
      r.action = action;
      r.arg = arg;
      px::buildAction(r.frame, action, arg);
      enqueue(r, true);
      sent = true;
    }
  }
  CmdResult res;
  if (!sent) {
    res = CmdResult::NotSent;
  } else if (xSemaphoreTake(cmdSem_, pdMS_TO_TICKS(timeoutMs)) == pdTRUE) {
    res = cmdOk_ ? CmdResult::Accepted : CmdResult::Refused;
  } else {
    { AppLock l; cmdPending_ = false; }
    res = CmdResult::NoResponse;
  }
  xSemaphoreGive(cmdMutex_);
  return res;
}

void Panel::onTimeout() {
  stats_.timeouts++;
  if (cur_.retries > 0) {
    cur_.retries--;
    Req r = cur_;
    send(r);
    return;
  }
  inFlight_ = false;
  if (cur_.kind == RQ_ACTION) devlog("Panel: no reply to action 0x%02X (arg %u)", cur_.action, cur_.arg);
  if (cur_.kind == RQ_ACTION && cmdCb_) cmdCb_(false, cur_.action, cur_.arg);
  if (cur_.kind == RQ_ACTION) signalCmd(false);
  if (cur_.kind == RQ_EEPROM && pendingLabelReads_ > 0) pendingLabelReads_--;
  bool handshake = cur_.kind == RQ_INITIATE || cur_.kind == RQ_START || cur_.kind == RQ_LOGIN;
  if (handshake) {
    handshakeFails_++;
    reportJunk(true);
    if (handshakeFails_ <= 3 || handshakeFails_ % 12 == 0)
      devlog("Panel: no reply to %s (%lu bytes received in total). Check Tx/Rx order, GND and the J1 plug.", reqName(cur_.kind),
             (unsigned long)stats_.rxBytes);
  }
  if (handshake || ++consecutiveTimeouts_ >= PANEL_MAX_CONSECUTIVE_TIMEOUTS) {
    consecutiveTimeouts_ = 0;
    dropSession(state_ == LinkState::Online);
  }
}

void Panel::loop() {
  AppLock lock;
  uint32_t now = millis();

  if (state_ == LinkState::Released) {
    if (releaseUntil_ && (int32_t)(now - releaseUntil_) >= 0) {
      releaseUntil_ = 0;
      state_ = LinkState::Disconnected;
      reconnectAtMs_ = now;
      bump();
    }
    return;  // the serial bridge owns the port while released
  }

  // RX: fixed 37-byte frames, resync one byte at a time on checksum failure (as PAI does)
  while (port_->available()) {
    if (rxLen_ > 0 && now - lastByteMs_ > 250) {  // stale partial frame: count it as junk
      for (size_t i = 0; i < rxLen_ && junkLen_ < 16; i++) junk_[junkLen_++] = rxBuf_[i];
      stats_.discardedBytes += rxLen_;
      rxLen_ = 0;
    }
    lastByteMs_ = now;
    rxBuf_[rxLen_++] = (uint8_t)port_->read();
    stats_.rxBytes++;
    if (rxLen_ == px::FRAME) {
      if (px::frameValid(rxBuf_)) {
        handleFrame(rxBuf_);
        rxLen_ = 0;
      } else {
        stats_.checksumErrors++;
        stats_.discardedBytes++;
        if (junkLen_ < 16) junk_[junkLen_++] = rxBuf_[0];
        memmove(rxBuf_, rxBuf_ + 1, --rxLen_);
      }
    }
  }

  if (inFlight_ && now - sentMs_ > PANEL_REPLY_TIMEOUT_MS) onTimeout();
  reportJunk(false);

  if ((state_ == LinkState::Disconnected || state_ == LinkState::AuthFailed) && (int32_t)(now - reconnectAtMs_) >= 0) {
    startSession();
  }

  if (!inFlight_ && qCount_ == 0 && state_ == LinkState::Online && (int32_t)(now - nextPollMs_) >= 0) {
    static const uint8_t blocksNew[] = {0, 1, 2, 7};
    int n = id_.fwVersion >= 6 ? 4 : 3;
    Req r{};
    r.kind = RQ_STATUS;
    r.retries = 1;
    r.addr = 0x8000 + blocksNew[pollIdx_ % n];
    px::buildReadStatus(r.frame, blocksNew[pollIdx_ % n]);
    pollIdx_ = (pollIdx_ + 1) % n;
    enqueue(r, false);
    nextPollMs_ = now + PANEL_POLL_INTERVAL_MS;
  }

  if (!inFlight_ && qCount_ > 0) {
    Req r = q_[qHead_];
    qHead_ = (qHead_ + 1) % QN;
    qCount_--;
    send(r);
  }
}

bool Panel::arm(uint8_t partition, uint8_t action) {
  if (state_ != LinkState::Online || partition < 1 || partition > MAX_PARTITIONS) return false;
  Req r{};
  r.kind = RQ_ACTION;
  r.retries = 1;
  r.action = action;
  r.arg = partition - 1;
  px::buildAction(r.frame, action, r.arg);
  enqueue(r, true);
  return true;
}

bool Panel::toggleBypass(uint8_t zone) {
  if (state_ != LinkState::Online || zone < 1 || zone > MAX_ZONES) return false;
  Req r{};
  r.kind = RQ_ACTION;
  r.retries = 0;  // toggles: a retry after a lost reply could undo it
  r.action = px::ACT_BYPASS_TOGGLE;
  r.arg = zone - 1;
  px::buildAction(r.frame, r.action, r.arg);
  enqueue(r, true);
  return true;
}

bool Panel::pgm(uint8_t pgm, uint8_t action) {
  if (state_ != LinkState::Online || pgm < 1 || pgm > MAX_PGMS) return false;
  Req r{};
  r.kind = RQ_ACTION;
  r.retries = 1;
  r.action = action;
  r.arg = pgm - 1;
  px::buildAction(r.frame, action, r.arg);
  enqueue(r, true);
  return true;
}

bool Panel::clearAlarmMemory(uint8_t partition) { return arm(partition, px::ACT_CLEAR_ALARM_MEMORY); }

bool Panel::setTime(int y, int mo, int d, int h, int mi) {
  if (state_ != LinkState::Online) return false;
  Req r{};
  r.kind = RQ_SETTIME;
  r.retries = 1;
  px::buildSetTime(r.frame, y, mo, d, h, mi);
  enqueue(r, false);
  return true;
}

void Panel::reconnect() {
  AppLock lock;
  if (state_ == LinkState::Released) releaseUntil_ = millis();
  dropSession(false);
  reconnectAtMs_ = millis() + 200;
}

void Panel::reloadLabels() {
  AppLock lock;
  labelsLoaded_ = false;
  if (state_ == LinkState::Online) queueLabelReads();
}

void Panel::release(uint32_t minutes) {
  AppLock lock;
  if (state_ == LinkState::Online) {
    uint8_t f[px::FRAME];
    px::buildClose(f);
    port_->write(f, px::FRAME);
    port_->flush();
    logPacket(f, true);
  }
  qCount_ = 0;
  inFlight_ = false;
  rxLen_ = 0;
  state_ = LinkState::Released;
  devlog("Panel: serial port released for %lu min", (unsigned long)minutes);
  releaseUntil_ = millis() + minutes * 60000UL;
  if (releaseUntil_ == 0) releaseUntil_ = 1;
  bump();
}
