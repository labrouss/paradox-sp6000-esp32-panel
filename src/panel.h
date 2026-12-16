#pragma once
#include <Arduino.h>
#include <functional>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "config.h"
#include "protocol.h"

enum class LinkState : uint8_t { Released, Disconnected, Initiating, Starting, LoggingIn, LoadingLabels, Online, AuthFailed };
const char* linkStateName(LinkState s);

struct ZoneInfo {
  char label[17] = "";
  uint8_t definition = 0;   // 0 = disabled
  uint8_t partition = 1;    // 1-based
  bool bypassable = true;
  bool open = false, tamper = false, fire = false, alarm = false, wasInAlarm = false, bypassed = false;
  bool lowBattery = false, supervision = false;
  bool enabled() const { return definition != 0; }
};

struct PartitionInfo {
  char label[17] = "";
  px::PartitionStatus st{};
};

struct PgmInfo {
  char label[17] = "";
  bool on = false;
};

struct PacketRec {
  uint32_t ms;
  uint32_t epoch;
  bool tx;
  uint8_t data[px::FRAME];
};

struct LinkStats {
  uint32_t rxBytes = 0, discardedBytes = 0;
  uint32_t rx = 0, tx = 0, checksumErrors = 0, timeouts = 0, relogins = 0, errors = 0;
  uint32_t lastRxMs = 0, sessionStartMs = 0;
  uint32_t respTotalMs = 0, respCount = 0;
  uint8_t lastError = 0;
  uint16_t perMinute[30] = {0};  // packets per minute ring
  uint32_t minuteStamp = 0;
};

// Single-threaded: call loop() from the Arduino loop task. All public state must be read under appLock().
class Panel {
 public:
  using EventCb = std::function<void(const px::LiveEvent&)>;
  using CmdCb = std::function<void(bool ok, uint8_t action, uint8_t arg)>;

  void begin(HardwareSerial* port, uint8_t loginMode, const char* credential);
  void loop();
  void setCredential(uint8_t loginMode, const char* value);  // mode 0 = PC password, 1 = user PIN

  // Commands (queued, fire-and-forget). Return false if the queue is full or the link is not online.
  bool arm(uint8_t partition, uint8_t action);  // px::ACT_*
  bool toggleBypass(uint8_t zone);
  bool pgm(uint8_t pgm, uint8_t action);
  bool clearAlarmMemory(uint8_t partition);

  // Submit an action and block (without holding appLock) until the panel accepts, refuses,
  // or stops answering. Serialized: one synchronous command at a time.
  enum class CmdResult : uint8_t { NotSent, Accepted, Refused, NoResponse };
  CmdResult submitActionSync(uint8_t action, uint8_t arg, uint8_t retries, uint32_t timeoutMs);
  bool setTime(int y, int mo, int d, int h, int mi);
  void reconnect();
  void reloadLabels();
  void release(uint32_t minutes);  // free the serial port for BabyWare

  void onEvent(EventCb cb) { eventCb_ = cb; }
  void onCommandResult(CmdCb cb) { cmdCb_ = cb; }

  // State (read under appLock)
  LinkState state() const { return state_; }
  const px::PanelIdentity& identity() const { return id_; }
  const ZoneInfo& zone(int i) const { return zones_[i]; }        // 0-based index
  const PartitionInfo& partition(int i) const { return parts_[i]; }
  const PgmInfo& pgmInfo(int i) const { return pgms_[i]; }
  const char* userLabel(int i) const { return users_[i]; }
  const px::StatusSnapshot& status() const { return snap_; }
  const LinkStats& stats() const { return stats_; }
  bool labelsLoaded() const { return labelsLoaded_; }
  uint32_t labelsLoadedEpoch() const { return labelsEpoch_; }
  uint32_t releaseUntilMs() const { return releaseUntil_; }
  uint32_t stateVersion() const { return version_; }
  bool partitionsZeroBased() const { return zeroBasedPart_; }
  // Packet ring, newest first
  int packetCount() const { return pktCount_; }
  const PacketRec& packet(int newestIndex) const;
  HardwareSerial* port() { return port_; }

 private:
  enum ReqKind : uint8_t { RQ_INITIATE, RQ_START, RQ_LOGIN, RQ_EEPROM, RQ_STATUS, RQ_ACTION, RQ_SETTIME, RQ_CLOSE };
  struct Req {
    ReqKind kind;
    uint8_t frame[px::FRAME];
    uint16_t addr;
    uint8_t retries;
    uint8_t action, arg;
  };

  void send(const Req& r);
  void handleFrame(const uint8_t* f);
  void onTimeout();
  void enqueue(const Req& r, bool front);
  void startSession();
  void dropSession(bool countRelogin);
  void queueLabelReads();
  void handleEeprom(uint16_t addr, const uint8_t* data);
  void applyStatus(uint8_t block, const uint8_t* data);
  void logPacket(const uint8_t* f, bool tx);
  void bump() { version_++; }
  void signalCmd(bool ok);  // wake a submitActionSync waiter if this reply is the one it sent

  // Synchronous-command coordination (one outstanding at a time)
  SemaphoreHandle_t cmdSem_ = nullptr;    // given by the loop task when the awaited action completes
  SemaphoreHandle_t cmdMutex_ = nullptr;  // serializes submitActionSync callers
  volatile bool cmdPending_ = false;
  volatile bool cmdOk_ = false;
  uint8_t cmdAction_ = 0, cmdArg_ = 0;

  HardwareSerial* port_ = nullptr;
  uint16_t pcPassword_ = 0;
  uint8_t loginMode_ = 0;      // 0 = PC password (WinLoad), 1 = user code (keypad), 2 = auto (try both)
  uint8_t activeMethod_ = 1;   // in auto mode, the method of the current attempt (0/1)
  uint8_t autoFails_ = 0;      // consecutive rejections in auto mode (both methods = 2)
  char cred_[8] = {0};         // raw credential string
  uint8_t effectiveMethod() const { return loginMode_ == 2 ? activeMethod_ : loginMode_; }
  LinkState state_ = LinkState::Disconnected;
  px::PanelIdentity id_;
  uint8_t startReply_[px::FRAME] = {0};

  // RX framing
  uint8_t rxBuf_[px::FRAME * 2];
  size_t rxLen_ = 0;
  uint32_t lastByteMs_ = 0;

  // Request queue (ring)
  static constexpr int QN = 64;
  Req q_[QN];
  int qHead_ = 0, qCount_ = 0;
  bool inFlight_ = false;
  Req cur_{};
  uint32_t sentMs_ = 0;
  int consecutiveTimeouts_ = 0;
  uint32_t nextPollMs_ = 0, reconnectAtMs_ = 0, releaseUntil_ = 0;
  uint8_t pollIdx_ = 0;
  uint8_t junk_[16];
  int junkLen_ = 0;
  uint32_t junkReportMs_ = 0, junkSince_ = 0, handshakeFails_ = 0;
  void reportJunk(bool force);
  int pendingLabelReads_ = 0;

  ZoneInfo zones_[MAX_ZONES];
  PartitionInfo parts_[MAX_PARTITIONS];
  PgmInfo pgms_[MAX_PGMS];
  char users_[MAX_USERS_PANEL][17] = {{0}};
  uint8_t rawZonePart_[MAX_ZONES] = {0};
  bool zeroBasedPart_ = false;
  px::StatusSnapshot snap_{};
  LinkStats stats_;
  bool labelsLoaded_ = false;
  uint32_t labelsEpoch_ = 0;
  uint32_t version_ = 0;

  PacketRec pkts_[PACKET_RING_SIZE];
  int pktHead_ = 0, pktCount_ = 0;

  EventCb eventCb_;
  CmdCb cmdCb_;
};

extern Panel panel;

// Global application lock shared by the loop task and the HTTP server task.
void appLockInit();
struct AppLock {
  AppLock();
  ~AppLock();
};
