#pragma once
#include <Arduino.h>

#include <vector>

#include "config.h"

enum Role : uint8_t { ROLE_OPERATOR = 0, ROLE_ADMIN = 1 };

struct UserRec {
  uint8_t used;
  uint8_t role;
  uint8_t totpOn;
  uint8_t recovUsed;           // bitmask of used recovery codes
  char name[24];
  uint8_t salt[16];
  uint8_t hash[32];            // PBKDF2-HMAC-SHA256(password)
  uint8_t pinSalt[8];
  uint8_t pinHash[32];         // PBKDF2-HMAC-SHA256(PIN)
  uint8_t totp[20];            // TOTP secret
  int64_t lastStep;            // last accepted TOTP step (replay protection)
  uint8_t recov[8][16];        // SHA-256(recovery code), truncated
  uint8_t devTok[4][16];       // SHA-256(trusted device token), truncated
  uint32_t devExp[4];
  uint32_t lockUntil;          // unix time
  uint8_t fails;
  uint8_t pinFails;
  uint16_t _pad;
  uint32_t pinLockUntil;
};

enum class LoginResult { NeedTotp, LoggedIn, Bad, Locked, ClockNotSet };

struct SessionInfo {
  char token[33];
  int user;
  uint32_t created, lastSeen;
  char ip[16];
};

class Auth {
 public:
  void begin();
  bool hasUsers() const;
  const char* setupCode() const { return setupCode_; }   // shown on the OLED until the first admin exists

  // First-run setup: create the first admin (TOTP not active until confirmed)
  bool setupCreateAdmin(const char* code, const char* name, const char* pass, const char* pin, String& secretB32, String& err);
  // Confirm a pending user's authenticator. Fills 8 recovery codes.
  bool confirmTotp(int user, uint32_t code, std::vector<String>& recovery, String& err);
  int pendingSetupUser() const { return pendingUser_; }

  // Login
  LoginResult loginPassword(const char* name, const char* pass, const char* ip, const char* deviceToken, String& ticketOrSession);
  bool loginSecondFactor(const char* ticket, const char* code, bool recovery, bool trust, const char* ip, String& session,
                         String& deviceToken, String& err);

  // Sessions
  int validate(const char* token, const char* ip);  // returns user index or -1; refreshes lastSeen
  void logout(const char* token);
  void logoutAll(int user);
  std::vector<SessionInfo> sessions() const;

  // Step-up checks
  bool checkPin(int user, const char* pin, String& err);
  bool checkTotp(int user, const char* code);

  // Administration
  int userCount() const;
  const UserRec& user(int i) const { return users_[i]; }
  bool addUser(const char* name, const char* pass, const char* pin, uint8_t role, String& secretB32, int& idx, String& err);
  bool deleteUser(int i, String& err);
  bool changePassword(int i, const char* oldPass, const char* newPass, String& err);
  bool changePin(int i, const char* pin, String& err);
  bool regenerateRecovery(int i, std::vector<String>& codes);
  int recoveryLeft(int i) const;
  void forgetDevices(int i);
  static String otpauthUri(const char* user, const String& secretB32, const char* issuer);

 private:
  UserRec users_[MAX_APP_USERS];
  struct Session { bool used; char token[33]; int user; uint32_t created, lastSeen; char ip[16]; } sess_[MAX_SESSIONS];
  struct Ticket { bool used; char token[33]; int user; uint32_t exp; } tickets_[4];
  struct IpFail { char ip[16]; uint8_t fails; uint32_t until; } ipFails_[8];
  char setupCode_[7] = "";
  int pendingUser_ = -1;

  void save();
  int find(const char* name) const;
  static void pbkdf2(const char* pw, const uint8_t* salt, size_t saltLen, uint32_t iter, uint8_t out[32]);
  static void sha256trunc(const uint8_t* d, size_t n, uint8_t out[16]);
  static void randomToken(char out[33]);
  bool ipLocked(const char* ip);
  void ipFail(const char* ip);
  String newSession(int user, const char* ip);
  void makeRecovery(int user, std::vector<String>& codes);
};

extern Auth auth;
uint32_t nowEpoch();
bool clockValid();
