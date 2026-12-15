#include "protocol.h"

#include <string.h>

namespace px {

uint8_t checksum(const uint8_t* d, size_t n) {
  uint32_t r = 0;
  for (size_t i = 0; i < n; i++) r += d[i];
  return (uint8_t)(r & 0xFF);
}

bool frameValid(const uint8_t f[FRAME]) { return checksum(f, FRAME - 1) == f[FRAME - 1]; }

static void finish(uint8_t f[FRAME]) { f[FRAME - 1] = checksum(f, FRAME - 1); }

void buildInitiate(uint8_t f[FRAME]) {
  memset(f, 0, FRAME);
  f[0] = 0x72;
  finish(f);
}

void buildStart(uint8_t f[FRAME], uint8_t sourceId) {
  memset(f, 0, FRAME);
  f[0] = 0x5F;
  f[1] = 0x20;
  f[33] = sourceId;  // 0x01 Winload_Direct, 0x05 user/keypad
  finish(f);
}

static uint8_t hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return 0;
}

uint8_t encodeUserCodePair(char hi, char lo) {
  uint8_t v = (hexNibble(hi) << 4) | hexNibble(lo);
  if (v < 10) v += 0xA0;  // Paradox stores a leading-zero group (00..09) as 0xA0..0xA9
  return v;
}

void buildInitializeUserCode(uint8_t f[FRAME], const uint8_t r[FRAME], const char* code) {
  memset(f, 0, FRAME);
  f[0] = 0x00;
  f[4] = r[4];                        // product_id
  f[5] = r[5]; f[6] = r[6]; f[7] = r[7];  // firmware
  f[8] = r[8]; f[9] = r[9];           // panel_id
  f[10] = 0x00; f[11] = 0x00;         // PC password left blank
  f[13] = 0x55;                       // source_method: user-code login
  size_t n = code ? strlen(code) : 0;
  if (n >= 2) f[14] = encodeUserCodePair(code[0], code[1]);
  if (n >= 4) f[15] = encodeUserCodePair(code[2], code[3]);
  if (n >= 6) f[16] = encodeUserCodePair(code[4], code[5]);
  f[33] = 0x05;                       // source_id: user/keypad
  finish(f);
}

void buildInitialize(uint8_t f[FRAME], const uint8_t r[FRAME], uint16_t pcPassword) {
  memset(f, 0, FRAME);
  f[0] = 0x00;
  f[4] = r[4];                        // product_id
  f[5] = r[5]; f[6] = r[6]; f[7] = r[7];  // firmware
  f[8] = r[8]; f[9] = r[9];           // panel_id (big endian)
  f[10] = pcPassword >> 8;            // pc_password, 2 bytes
  f[11] = pcPassword & 0xFF;
  f[12] = 0x19;                       // _not_used1 (as PAI sends)
  f[13] = 0x00;                       // source_method: Winload connection
  // f[14..17] user_code = 0, f[18..32] padding
  f[33] = 0x02;                       // source_id (as PAI sends)
  // f[34..35] user_id = 0
  finish(f);
}

void buildReadEeprom(uint8_t f[FRAME], uint16_t address) {
  memset(f, 0, FRAME);
  f[0] = 0x50;
  f[2] = address >> 8;
  f[3] = address & 0xFF;
  f[33] = 0x01;
  finish(f);
}

void buildAction(uint8_t f[FRAME], uint8_t action, uint8_t argument) {
  memset(f, 0, FRAME);
  f[0] = 0x40;
  f[2] = action;
  f[3] = argument;
  f[33] = 0x01;
  finish(f);
}

void buildSetTime(uint8_t f[FRAME], int year, int month, int day, int hour, int minute) {
  memset(f, 0, FRAME);
  f[0] = 0x30;
  f[4] = year / 100;
  f[5] = year % 100;
  f[6] = month;
  f[7] = day;
  f[8] = hour;
  f[9] = minute;
  f[33] = 0x01;
  finish(f);
}

void buildClose(uint8_t f[FRAME]) {
  memset(f, 0, FRAME);
  f[0] = 0x70;
  f[32] = 0x05;  // panel_will_disconnect
  f[33] = 0x01;
  finish(f);
}

bool parsePcPassword(const char* s, uint16_t* out) {
  if (!s || strlen(s) == 0 || strlen(s) > 4) return false;
  uint16_t v = 0;
  for (const char* p = s; *p; p++) {
    char c = *p;
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else return false;
    v = (v << 4) | d;
  }
  *out = v;
  return true;
}

ReplyType classify(const uint8_t f[FRAME], bool afterInitialize) {
  uint8_t hi = f[0] >> 4;
  if (f[0] == 0x72 && f[1] == 0xFF) return R_INITIATE;
  if (f[0] == 0x10) return R_LOGIN_OK;
  if (hi == 0x0) return afterInitialize ? R_ERROR : (f[4] > 0 ? R_START : R_UNKNOWN);
  if (hi == 0x7) return R_ERROR;
  if (hi == 0x5) return f[2] == 0x80 ? R_STATUS : R_EEPROM;
  if (hi == 0x4) return R_ACTION;
  if (hi == 0x3) return R_SETTIME;
  if (hi == 0xE) return R_EVENT;
  return R_UNKNOWN;
}

static uint8_t hexInt(uint8_t b) { return (b >> 4) * 10 + (b & 0x0F); }  // PAI HexInt

void parseInitiate(const uint8_t f[FRAME], PanelIdentity* id) {
  id->productId = f[7];
  id->fwVersion = hexInt(f[9]);
  id->fwRevision = hexInt(f[10]);
  id->fwBuild = hexInt(f[11]);
  memcpy(id->serial, f + 12, 4);
  int n = 0;
  for (int i = 0; i < 8; i++) {
    char c = (char)f[28 + i];
    if (c >= 32 && c < 127) id->model[n++] = c;
  }
  while (n > 0 && id->model[n - 1] == ' ') n--;
  id->model[n] = 0;
}

void parseStart(const uint8_t f[FRAME], PanelIdentity* id) {
  id->productId = f[4];                 // correct product code (parseInitiate's is unreliable)
  id->fwVersion = hexInt(f[5]);         // BCD like the initiate reply: 0x18 -> 18, not 24
  id->fwRevision = hexInt(f[6]);
  id->fwBuild = hexInt(f[7]);
  id->panelId = (uint16_t)f[8] << 8 | f[9];
}

const char* productName(uint8_t p) {
  switch (p) {
    case 21: return "SP5500";
    case 22: return "SP6000";
    case 23: return "SP7000";
    case 26: return "SP4000";
    case 27: return "SP65";
    case 28: return "SP5500+";
    case 29: return "SP6000+";
    case 30: return "SP7000+";
    case 64: return "MG5000";
    case 65: return "MG5050";
    case 66: return "MG5075";
    case 67: return "MG5050+";
    case 100: return "MG6250";
    default: return "Unknown";
  }
}

static void copyLabel(const uint8_t* src, char* dst) {
  int n = 0;
  for (int i = 0; i < 16; i++) {
    uint8_t c = src[i];
    dst[n++] = (c >= 32 && c < 127) ? (char)c : (c == 0 ? ' ' : '?');
  }
  while (n > 0 && dst[n - 1] == ' ') n--;
  dst[n] = 0;
}

void parseEvent(const uint8_t f[FRAME], LiveEvent* ev) {
  ev->flags = f[0] & 0x0F;
  ev->year = f[1] * 100 + f[2];
  ev->month = f[3];
  ev->day = f[4];
  ev->hour = f[5];
  ev->minute = f[6];
  ev->major = f[7];
  ev->minor = f[8];
  ev->partition = f[9] + 1;
  copyLabel(f + 15, ev->label);
}

const char* errorText(uint8_t code) {
  switch (code) {
    case 0x00: return "Requested command did not work";
    case 0x01: return "User code is invalid";
    case 0x02: return "Partition in code lockout";
    case 0x05: return "Panel will disconnect";
    case 0x10: return "Panel not connected";
    case 0x11: return "Panel already connected";
    case 0x12: return "Invalid PC password";
    case 0x13: return "Winload on phone line";
    case 0x14: return "Invalid module address";
    case 0x15: return "Cannot write in RAM";
    case 0x16: return "Upgrade request failed";
    case 0x17: return "Record number out of range";
    case 0x19: return "Invalid record type";
    case 0x1A: return "Multi-bus not supported";
    case 0x1B: return "Incorrect number of users";
    case 0x1C: return "Invalid label number";
    default: return "Unknown error";
  }
}

static uint32_t bits32(const uint8_t* d) {  // StatusAdapter: bit j of byte i -> item i*8+j+1
  return (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
}

static float round1(float v) { return (float)((int)(v * 10.0f + 0.5f)) / 10.0f; }

void parseStatusBlock(uint8_t block, const uint8_t d[32], StatusSnapshot* s) {
  switch (block) {
    case 0:
      memcpy(s->troubles, d, 5);
      s->panelYear = d[5] * 100 + d[6];
      s->panelMonth = d[7];
      s->panelDay = d[8];
      s->panelHour = d[9];
      s->panelMinute = d[10];
      s->vdc = round1(d[11] * (20.3f - 1.4f) / 255.0f + 1.4f);
      s->battery = round1(d[12] * 22.8f / 255.0f);
      s->dc = round1(d[13] * 22.8f / 255.0f);
      s->zoneOpen = bits32(d + 15);
      s->zoneTamper = bits32(d + 19);
      s->zoneFire = bits32(d + 27);
      break;
    case 1:
      s->zoneSupervision = bits32(d + 0);
      s->zoneLowBattery = bits32(d + 9);
      for (int i = 0; i < 2; i++) {
        const uint8_t* p = d + 13 + i * 4;
        PartitionStatus& ps = s->part[i];
        ps.fire = p[0] & 0x80;
        ps.audible = p[0] & 0x40;
        ps.silent = p[0] & 0x20;
        ps.strobe = p[0] & 0x10;
        ps.alarm = (p[0] & 0xF0) || (p[2] & 0x80);
        ps.stay = p[0] & 0x04;
        ps.sleep = p[0] & 0x02;
        ps.arm = p[0] & 0x01;
        ps.bypassedZones = p[1] & 0x08;
        ps.alarmMemory = p[1] & 0x04;
        ps.entryDelay = p[1] & 0x02;
        ps.exitDelay = p[1] & 0x01;
        ps.stayD = p[3] & 0x04;
        ps.force = p[3] & 0x02;
        ps.ready = p[3] & 0x01;
      }
      break;
    case 2:
      memcpy(s->zoneStatus, d, 32);
      break;
    case 7: {
      uint16_t on = 0;
      for (int i = 0; i < 16; i++)
        if (d[i] & 32) on |= (1u << i);
      s->pgmOn = on;
      break;
    }
    default:
      break;
  }
}

const char* troubleName(int byteIndex, int bit) {
  static const char* T[5][8] = {
      // bit 7 .. bit 0
      {"Timer loss", "Fire loop", "Module tamper", "Zone tamper", "Communication", "Bell", "Power", "RF low battery"},
      {"RF interference", nullptr, nullptr, nullptr, nullptr, nullptr, "Module supervision", "Zone supervision"},
      {nullptr, "Repeater battery", "Repeater AC loss", "Keypad battery", "Keypad AC", "Aux output overload", "AC failure", "Low battery"},
      {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "Bell output overload", "Bell disconnected"},
      {nullptr, nullptr, "PC fail to communicate", "Voice fail to communicate", "Pager fail to communicate", "Central 2 FTC", "Central 1 FTC", "Telephone line"},
  };
  if (byteIndex < 0 || byteIndex > 4 || bit < 0 || bit > 7) return nullptr;
  return T[byteIndex][7 - bit];
}

const char* zoneDefinitionName(uint8_t def) {
  switch (def) {
    case 0: return "Disabled";
    case 1: return "Entry delay 1";
    case 2: return "Entry delay 2";
    case 3: return "Entry delay 1 (full)";
    case 4: return "Entry delay 2 (full)";
    case 5: return "Follow";
    case 6: return "Follow (sleep/full)";
    case 7: return "Follow (full)";
    case 8: return "Instant";
    case 9: return "Instant (sleep/full)";
    case 10: return "Instant (full)";
    case 11: return "Instant fire";
    case 12: return "Delayed fire";
    case 13: return "Instant fire silent";
    case 14: return "Delayed fire silent";
    case 15: return "24h buzzer";
    case 16: return "24h burglary";
    case 17: return "24h hold-up";
    case 18: return "24h gas";
    case 19: return "24h heat";
    case 20: return "24h water";
    case 21: return "24h freeze";
    case 22: return "24h panic";
    case 23: return "Follow (no pre-alarm)";
    case 24: return "Instant (no pre-alarm)";
    case 25: return "Keyswitch maintained";
    case 26: return "Keyswitch momentary";
    case 33: return "Instant no pre-alarm (stay)";
    case 34: return "Instant no pre-alarm (sleep)";
    case 35: return "Entry delay 1 stay/full instant";
    case 36: return "Entry delay 1 full instant";
    default: return "Unknown";
  }
}

}  // namespace px
