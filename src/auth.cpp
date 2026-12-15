#include "auth.h"

#include <Preferences.h>
#include <esp_system.h>
#include <time.h>

#include "crypto_util.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"

Auth auth;

uint32_t nowEpoch() { return (uint32_t)time(nullptr); }
bool clockValid() { return time(nullptr) > 1700000000; }

void Auth::pbkdf2(const char* pw, const uint8_t* salt, size_t saltLen, uint32_t iter, uint8_t out[32]) {
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_pkcs5_pbkdf2_hmac(&ctx, (const unsigned char*)pw, strlen(pw), salt, saltLen, iter, 32, out);
  mbedtls_md_free(&ctx);
}

void Auth::sha256trunc(const uint8_t* d, size_t n, uint8_t out[16]) {
  uint8_t h[32];
  mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), d, n, h);
  memcpy(out, h, 16);
}

void Auth::randomToken(char out[33]) {
  uint8_t r[16];
  esp_fill_random(r, sizeof(r));
  std::string h = toHex(r, 16);
  memcpy(out, h.c_str(), 32);
  out[32] = 0;
}

void Auth::begin() {
  memset(users_, 0, sizeof(users_));
  memset(sess_, 0, sizeof(sess_));
  memset(tickets_, 0, sizeof(tickets_));
  memset(ipFails_, 0, sizeof(ipFails_));
  Preferences p;
  p.begin("auth", true);
  if (p.getBytesLength("users") == sizeof(users_)) p.getBytes("users", users_, sizeof(users_));
  p.end();
  // A user created during setup but never confirmed is discarded on reboot
  for (auto& u : users_)
    if (u.used && !u.totpOn) memset(&u, 0, sizeof(u));
  if (!hasUsers()) {
    snprintf(setupCode_, sizeof(setupCode_), "%06u", (unsigned)(esp_random() % 1000000));
  }
}

void Auth::save() {
  Preferences p;
  p.begin("auth", false);
  p.putBytes("users", users_, sizeof(users_));
  p.end();
}

bool Auth::hasUsers() const {
  for (const auto& u : users_)
    if (u.used && u.totpOn) return true;
  return false;
}

int Auth::userCount() const {
  int n = 0;
  for (const auto& u : users_)
    if (u.used) n++;
  return n;
}

int Auth::find(const char* name) const {
  for (int i = 0; i < MAX_APP_USERS; i++)
    if (users_[i].used && strcasecmp(users_[i].name, name) == 0) return i;
  return -1;
}

String Auth::otpauthUri(const char* user, const String& secret, const char* issuer) {
  return String("otpauth://totp/") + issuer + ":" + user + "?secret=" + secret + "&issuer=" + issuer +
         "&algorithm=SHA1&digits=6&period=30";
}

static bool validName(const char* n) {
  size_t l = strlen(n);
  if (l < 2 || l > 23) return false;
  for (const char* p = n; *p; p++)
    if (!isalnum((unsigned char)*p) && *p != '.' && *p != '_' && *p != '-') return false;
  return true;
}
static bool validPin(const char* p) {
  size_t l = strlen(p);
  if (l < 4 || l > 8) return false;
  for (const char* c = p; *c; c++)
    if (!isdigit((unsigned char)*c)) return false;
  return true;
}

bool Auth::addUser(const char* name, const char* pass, const char* pin, uint8_t role, String& secretB32, int& idx, String& err) {
  if (!validName(name)) { err = "Username: 2-23 letters, digits, . _ -"; return false; }
  if (strlen(pass) < 10) { err = "Password must be at least 10 characters"; return false; }
  if (!validPin(pin)) { err = "PIN must be 4-8 digits"; return false; }
  if (find(name) >= 0) { err = "User already exists"; return false; }
  idx = -1;
  for (int i = 0; i < MAX_APP_USERS; i++)
    if (!users_[i].used) { idx = i; break; }
  if (idx < 0) { err = "User limit reached"; return false; }
  UserRec& u = users_[idx];
  memset(&u, 0, sizeof(u));
  u.used = 1;
  u.role = role;
  strncpy(u.name, name, sizeof(u.name) - 1);
  esp_fill_random(u.salt, sizeof(u.salt));
  pbkdf2(pass, u.salt, sizeof(u.salt), PBKDF2_ITER_PASSWORD, u.hash);
  esp_fill_random(u.pinSalt, sizeof(u.pinSalt));
  pbkdf2(pin, u.pinSalt, sizeof(u.pinSalt), PBKDF2_ITER_PIN, u.pinHash);
  esp_fill_random(u.totp, sizeof(u.totp));
  u.lastStep = -1;
  secretB32 = base32Encode(u.totp, sizeof(u.totp)).c_str();
  pendingUser_ = idx;
  // Not saved until the authenticator is confirmed
  return true;
}

bool Auth::setupCreateAdmin(const char* code, const char* name, const char* pass, const char* pin, String& secretB32, String& err) {
  if (hasUsers()) { err = "Setup already completed"; return false; }
  if (!code || strcmp(code, setupCode_) != 0) { err = "Wrong setup code (shown on the device display)"; return false; }
  for (auto& u : users_)
    if (u.used && !u.totpOn) memset(&u, 0, sizeof(u));
  int idx;
  return addUser(name, pass, pin, ROLE_ADMIN, secretB32, idx, err);
}

void Auth::makeRecovery(int user, std::vector<String>& codes) {
  static const char* A = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  UserRec& u = users_[user];
  codes.clear();
  for (int i = 0; i < 8; i++) {
    char c[12];
    uint8_t r[10];
    esp_fill_random(r, sizeof(r));
    for (int k = 0; k < 10; k++) c[k + (k >= 5)] = A[r[k] & 31];
    c[5] = '-';
    c[11] = 0;
    codes.push_back(String(c));
    sha256trunc((const uint8_t*)c, 11, u.recov[i]);
  }
  u.recovUsed = 0;
}

bool Auth::confirmTotp(int user, uint32_t code, std::vector<String>& recovery, String& err) {
  if (user < 0 || user >= MAX_APP_USERS || !users_[user].used) { err = "No pending user"; return false; }
  if (!clockValid()) { err = "Device clock not set yet (waiting for NTP)"; return false; }
  UserRec& u = users_[user];
  if (!totpVerify(u.totp, sizeof(u.totp), nowEpoch(), code, &u.lastStep)) { err = "Code did not match. Check the phone's clock."; return false; }
  u.totpOn = 1;
  makeRecovery(user, recovery);
  save();
  pendingUser_ = -1;
  setupCode_[0] = 0;
  return true;
}

bool Auth::ipLocked(const char* ip) {
  for (auto& f : ipFails_)
    if (strcmp(f.ip, ip) == 0 && f.until > nowEpoch()) return true;
  return false;
}

void Auth::ipFail(const char* ip) {
  IpFail* slot = nullptr;
  for (auto& f : ipFails_)
    if (strcmp(f.ip, ip) == 0) slot = &f;
  if (!slot) {
    slot = &ipFails_[0];
    for (auto& f : ipFails_)
      if (f.until < slot->until) slot = &f;
    memset(slot, 0, sizeof(*slot));
    strncpy(slot->ip, ip, sizeof(slot->ip) - 1);
  }
  if (++slot->fails >= LOCKOUT_ATTEMPTS * 2) {
    slot->until = nowEpoch() + LOCKOUT_SEC;
    slot->fails = 0;
  }
}

String Auth::newSession(int user, const char* ip) {
  Session* s = nullptr;
  for (auto& x : sess_)
    if (!x.used) { s = &x; break; }
  if (!s) {  // evict least recently used
    s = &sess_[0];
    for (auto& x : sess_)
      if (x.lastSeen < s->lastSeen) s = &x;
  }
  memset(s, 0, sizeof(*s));
  s->used = true;
  randomToken(s->token);
  s->user = user;
  s->created = s->lastSeen = nowEpoch();
  strncpy(s->ip, ip, sizeof(s->ip) - 1);
  return String(s->token);
}

LoginResult Auth::loginPassword(const char* name, const char* pass, const char* ip, const char* deviceToken, String& out) {
  if (ipLocked(ip)) return LoginResult::Locked;
  int i = find(name);
  uint8_t h[32];
  if (i < 0 || !users_[i].totpOn) {
    uint8_t dummy[16] = {0};
    pbkdf2(pass, dummy, 16, PBKDF2_ITER_PASSWORD, h);  // equalize timing
    ipFail(ip);
    return LoginResult::Bad;
  }
  UserRec& u = users_[i];
  if (u.lockUntil > nowEpoch()) return LoginResult::Locked;
  pbkdf2(pass, u.salt, sizeof(u.salt), PBKDF2_ITER_PASSWORD, h);
  if (!constTimeEq(h, u.hash, 32)) {
    ipFail(ip);
    if (++u.fails >= LOCKOUT_ATTEMPTS) {
      u.lockUntil = nowEpoch() + LOCKOUT_SEC;
      u.fails = 0;
    }
    save();
    return LoginResult::Bad;
  }
  if (u.fails) { u.fails = 0; save(); }

  // Trusted device skips the second factor
  if (deviceToken && strlen(deviceToken) == 32) {
    uint8_t th[16];
    sha256trunc((const uint8_t*)deviceToken, 32, th);
    for (int k = 0; k < 4; k++)
      if (u.devExp[k] > nowEpoch() && constTimeEq(th, u.devTok[k], 16)) {
        out = newSession(i, ip);
        return LoginResult::LoggedIn;
      }
  }
  Ticket* t = &tickets_[0];
  for (auto& x : tickets_)
    if (!x.used || x.exp < nowEpoch()) { t = &x; break; }
  t->used = true;
  randomToken(t->token);
  t->user = i;
  t->exp = nowEpoch() + LOGIN_TICKET_SEC;
  out = t->token;
  return LoginResult::NeedTotp;
}

bool Auth::loginSecondFactor(const char* ticket, const char* code, bool recovery, bool trust, const char* ip, String& session,
                             String& deviceToken, String& err) {
  if (ipLocked(ip)) { err = "Too many attempts. Try again later."; return false; }
  Ticket* t = nullptr;
  for (auto& x : tickets_)
    if (x.used && x.exp >= nowEpoch() && strcmp(x.token, ticket) == 0) t = &x;
  if (!t) { err = "Sign-in expired. Start again."; return false; }
  UserRec& u = users_[t->user];
  bool ok = false;
  if (recovery) {
    String c(code);
    c.toUpperCase();
    c.trim();
    if (c.length() == 10) c = c.substring(0, 5) + "-" + c.substring(5);
    uint8_t h[16];
    sha256trunc((const uint8_t*)c.c_str(), c.length(), h);
    for (int k = 0; k < 8; k++)
      if (!(u.recovUsed & (1 << k)) && constTimeEq(h, u.recov[k], 16)) {
        u.recovUsed |= (1 << k);
        ok = true;
      }
  } else {
    if (!clockValid()) { err = "Device clock not set. Use a recovery code."; return false; }
    ok = totpVerify(u.totp, sizeof(u.totp), nowEpoch(), (uint32_t)atol(code), &u.lastStep);
  }
  if (!ok) {
    ipFail(ip);
    if (++u.fails >= LOCKOUT_ATTEMPTS) {
      u.lockUntil = nowEpoch() + LOCKOUT_SEC;
      u.fails = 0;
      t->used = false;
    }
    save();
    err = "Code not accepted";
    return false;
  }
  u.fails = 0;
  int userIdx = t->user;
  t->used = false;
  if (trust) {
    char tok[33];
    randomToken(tok);
    int slot = 0;
    for (int k = 0; k < 4; k++)
      if (u.devExp[k] < u.devExp[slot]) slot = k;
    sha256trunc((const uint8_t*)tok, 32, u.devTok[slot]);
    u.devExp[slot] = nowEpoch() + TRUSTED_DEVICE_DAYS * 86400UL;
    deviceToken = tok;
  }
  save();
  session = newSession(userIdx, ip);
  return true;
}

int Auth::validate(const char* token, const char* ip) {
  if (!token || strlen(token) != 32) return -1;
  uint32_t now = nowEpoch();
  for (auto& s : sess_) {
    if (!s.used) continue;
    if (constTimeEq((const uint8_t*)s.token, (const uint8_t*)token, 32)) {
      if (now - s.lastSeen > SESSION_IDLE_SEC || !users_[s.user].used) {
        s.used = false;
        return -1;
      }
      s.lastSeen = now;
      if (ip) strncpy(s.ip, ip, sizeof(s.ip) - 1);
      return s.user;
    }
  }
  return -1;
}

void Auth::logout(const char* token) {
  for (auto& s : sess_)
    if (s.used && strcmp(s.token, token) == 0) s.used = false;
}

void Auth::logoutAll(int user) {
  for (auto& s : sess_)
    if (s.used && (user < 0 || s.user == user)) s.used = false;
}

std::vector<SessionInfo> Auth::sessions() const {
  std::vector<SessionInfo> v;
  for (const auto& s : sess_) {
    if (!s.used) continue;
    SessionInfo i;
    memcpy(i.token, s.token, 33);
    i.user = s.user;
    i.created = s.created;
    i.lastSeen = s.lastSeen;
    memcpy(i.ip, s.ip, 16);
    v.push_back(i);
  }
  return v;
}

bool Auth::checkPin(int i, const char* pin, String& err) {
  if (i < 0 || i >= MAX_APP_USERS || !users_[i].used) { err = "Unknown user"; return false; }
  UserRec& u = users_[i];
  if (u.pinLockUntil > nowEpoch()) { err = "PIN locked. Try again in a minute."; return false; }
  uint8_t h[32];
  pbkdf2(pin ? pin : "", u.pinSalt, sizeof(u.pinSalt), PBKDF2_ITER_PIN, h);
  if (!constTimeEq(h, u.pinHash, 32)) {
    if (++u.pinFails >= PIN_LOCK_ATTEMPTS) {
      u.pinLockUntil = nowEpoch() + PIN_LOCK_SEC;
      u.pinFails = 0;
    }
    err = "Wrong PIN";
    return false;
  }
  u.pinFails = 0;
  return true;
}

bool Auth::checkTotp(int i, const char* code) {
  if (i < 0 || i >= MAX_APP_USERS || !users_[i].used || !clockValid() || !code) return false;
  UserRec& u = users_[i];
  bool ok = totpVerify(u.totp, sizeof(u.totp), nowEpoch(), (uint32_t)atol(code), &u.lastStep);
  if (ok) save();
  return ok;
}

bool Auth::deleteUser(int i, String& err) {
  if (i < 0 || i >= MAX_APP_USERS || !users_[i].used) { err = "Unknown user"; return false; }
  int admins = 0;
  for (const auto& u : users_)
    if (u.used && u.totpOn && u.role == ROLE_ADMIN) admins++;
  if (users_[i].role == ROLE_ADMIN && admins <= 1) { err = "Cannot delete the last admin"; return false; }
  logoutAll(i);
  memset(&users_[i], 0, sizeof(UserRec));
  save();
  return true;
}

bool Auth::changePassword(int i, const char* oldPass, const char* newPass, String& err) {
  UserRec& u = users_[i];
  uint8_t h[32];
  pbkdf2(oldPass, u.salt, sizeof(u.salt), PBKDF2_ITER_PASSWORD, h);
  if (!constTimeEq(h, u.hash, 32)) { err = "Current password is wrong"; return false; }
  if (strlen(newPass) < 10) { err = "Password must be at least 10 characters"; return false; }
  esp_fill_random(u.salt, sizeof(u.salt));
  pbkdf2(newPass, u.salt, sizeof(u.salt), PBKDF2_ITER_PASSWORD, u.hash);
  save();
  return true;
}

bool Auth::changePin(int i, const char* pin, String& err) {
  if (!validPin(pin)) { err = "PIN must be 4-8 digits"; return false; }
  UserRec& u = users_[i];
  esp_fill_random(u.pinSalt, sizeof(u.pinSalt));
  pbkdf2(pin, u.pinSalt, sizeof(u.pinSalt), PBKDF2_ITER_PIN, u.pinHash);
  save();
  return true;
}

bool Auth::regenerateRecovery(int i, std::vector<String>& codes) {
  if (i < 0 || i >= MAX_APP_USERS || !users_[i].used) return false;
  makeRecovery(i, codes);
  save();
  return true;
}

int Auth::recoveryLeft(int i) const {
  int n = 0;
  for (int k = 0; k < 8; k++)
    if (!(users_[i].recovUsed & (1 << k))) n++;
  return n;
}

void Auth::forgetDevices(int i) {
  memset(users_[i].devExp, 0, sizeof(users_[i].devExp));
  save();
}
