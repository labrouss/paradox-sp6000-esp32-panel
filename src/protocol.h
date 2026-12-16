#pragma once
// Paradox Spectra (SP) / Magellan (MG) serial protocol: 37-byte frames.
// Byte layouts follow PAI (github.com/ParadoxAlarmInterface/pai), spectra_magellan/parsers.py.
// Portable: no Arduino dependencies, unit-tested on the host (see test/).
#include <stddef.h>
#include <stdint.h>

namespace px {

constexpr size_t FRAME = 37;

uint8_t checksum(const uint8_t* d, size_t n);
bool frameValid(const uint8_t f[FRAME]);

// ---- Requests (to panel) -----------------------------------------------------------------
void buildInitiate(uint8_t f[FRAME]);                                   // 0x72
void buildStart(uint8_t f[FRAME], uint8_t sourceId = 0x01);              // 0x5F 0x20
// Uses product/firmware/panel id echoed from the StartCommunication reply.
void buildInitialize(uint8_t f[FRAME], const uint8_t startReply[FRAME], uint16_t pcPassword);  // 0x00, WinLoad/PC-password login
// User-code login (maragelis/ParadoxMqtt32 style): PC password zeroed, PIN in the user-code field, method 0x55, source 0x05.
void buildInitializeUserCode(uint8_t f[FRAME], const uint8_t startReply[FRAME], const char* userCode);
void buildReadEeprom(uint8_t f[FRAME], uint16_t address);              // 0x50
inline void buildReadStatus(uint8_t f[FRAME], uint8_t block) { buildReadEeprom(f, 0x8000 + block); }
void buildAction(uint8_t f[FRAME], uint8_t action, uint8_t argument);  // 0x40
void buildSetTime(uint8_t f[FRAME], int year, int month, int day, int hour, int minute);  // 0x30
void buildClose(uint8_t f[FRAME]);                                      // 0x70

// "1234" (hex digits as typed in the panel's PC password section) -> 0x1234
bool parsePcPassword(const char* s, uint16_t* out);
// Encode one 2-digit group of a user PIN the way the panel stores it (a 00..09 group becomes 0xA0..0xA9)
uint8_t encodeUserCodePair(char hi, char lo);

// PerformAction codes
enum Action : uint8_t {
  ACT_STAY_ARM = 0x01, ACT_FORCE_ARM = 0x02, ACT_SLEEP_ARM = 0x03, ACT_FULL_ARM = 0x04, ACT_DISARM = 0x05,
  ACT_BYPASS_TOGGLE = 0x10, ACT_CLEAR_ALARM_MEMORY = 0x1B,
  ACT_PGM_ON_OVERRIDE = 0x30, ACT_PGM_OFF_OVERRIDE = 0x31, ACT_PGM_ON = 0x32, ACT_PGM_OFF = 0x33,
  ACT_KEYPAD = 0x10,  // same byte as Bypass; the argument below selects a beep
};
enum KeypadBeep : uint8_t { BEEP_ONE = 0x04, BEEP_FAIL = 0x08, BEEP_TWICE = 0x0C, BEEP_ACCEPT = 0x10 };

// ---- Replies (from panel) ----------------------------------------------------------------
enum ReplyType : uint8_t {
  R_UNKNOWN, R_INITIATE, R_START, R_LOGIN_OK, R_STATUS, R_EEPROM, R_ACTION, R_SETTIME, R_ERROR, R_EVENT
};
// `afterInitialize` disambiguates a 0x00 reply (StartCommunication response vs. login failure).
ReplyType classify(const uint8_t f[FRAME], bool afterInitialize);

struct PanelIdentity {
  uint8_t productId = 0;
  uint8_t fwVersion = 0, fwRevision = 0, fwBuild = 0;
  uint16_t panelId = 0;
  char model[9] = {0};
  uint8_t serial[4] = {0};
};
void parseInitiate(const uint8_t f[FRAME], PanelIdentity* id);
void parseStart(const uint8_t f[FRAME], PanelIdentity* id);
const char* productName(uint8_t productId);

struct LiveEvent {
  int year, month, day, hour, minute;
  uint8_t major, minor;
  uint8_t partition;     // 1-based
  char label[17];
  uint8_t flags;         // low nibble of byte 0
};
void parseEvent(const uint8_t f[FRAME], LiveEvent* ev);

// Error reply: f[2] is the error code (0x12 = invalid PC password, ...)
const char* errorText(uint8_t code);

// ---- Status RAM blocks (ReadStatusResponse data, 32 bytes) -------------------------------
struct PartitionStatus {
  bool arm, stay, sleep, alarm, audible, silent, strobe, fire;
  bool entryDelay, exitDelay, ready, bypassedZones, alarmMemory, stayD, force;
};
struct StatusSnapshot {
  // block 0
  uint8_t troubles[5];
  float vdc, battery, dc;
  uint32_t zoneOpen, zoneTamper, zoneFire;
  int panelYear, panelMonth, panelDay, panelHour, panelMinute;
  // block 1
  uint32_t zoneLowBattery, zoneSupervision;
  PartitionStatus part[2];
  // block 2
  uint8_t zoneStatus[32];  // 0x80 was in alarm, 0x40 alarm, 0x08 bypassed, 0x04 shutdown
  // block 7 (fw >= 6)
  uint16_t pgmOn;
};
void parseStatusBlock(uint8_t block, const uint8_t data[32], StatusSnapshot* s);

// Trouble bit names (block 0 bytes 0..4, MSB first), nullptr where unused
const char* troubleName(int byteIndex, int bit);

// Zone definition (EEPROM 0x730 + 3*(zone-1))
const char* zoneDefinitionName(uint8_t def);

}  // namespace px
