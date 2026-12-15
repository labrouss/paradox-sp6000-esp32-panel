#include "crypto_util.h"

#include <string.h>

static inline uint32_t rol(uint32_t v, int b) { return (v << b) | (v >> (32 - b)); }

void sha1(const uint8_t* data, size_t len, uint8_t out[20]) {
  uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  uint64_t bitLen = (uint64_t)len * 8;
  size_t total = ((len + 8) / 64 + 1) * 64;
  uint8_t block[64];
  for (size_t off = 0; off < total; off += 64) {
    for (int i = 0; i < 64; i++) {
      size_t p = off + i;
      uint8_t b;
      if (p < len) b = data[p];
      else if (p == len) b = 0x80;
      else if (p >= total - 8) b = (uint8_t)(bitLen >> (8 * (total - 1 - p)));
      else b = 0;
      block[i] = b;
    }
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
      w[i] = (uint32_t)block[4 * i] << 24 | (uint32_t)block[4 * i + 1] << 16 | (uint32_t)block[4 * i + 2] << 8 | block[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
      uint32_t f, k;
      if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
      else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
      else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
      else { f = b ^ c ^ d; k = 0xCA62C1D6; }
      uint32_t t = rol(a, 5) + f + e + k + w[i];
      e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
  }
  for (int i = 0; i < 5; i++) {
    out[4 * i] = h[i] >> 24; out[4 * i + 1] = h[i] >> 16; out[4 * i + 2] = h[i] >> 8; out[4 * i + 3] = h[i];
  }
}

void hmacSha1(const uint8_t* key, size_t keyLen, const uint8_t* msg, size_t msgLen, uint8_t out[20]) {
  uint8_t k[64] = {0};
  if (keyLen > 64) sha1(key, keyLen, k);
  else memcpy(k, key, keyLen);
  uint8_t pad[64 + 64];  // inner buffer reused; message is short (8 bytes for HOTP)
  uint8_t inner[20];
  // inner = sha1((k ^ ipad) || msg)
  size_t innerLen = 64 + msgLen;
  uint8_t* buf = (msgLen <= 64) ? pad : new uint8_t[innerLen];
  for (int i = 0; i < 64; i++) buf[i] = k[i] ^ 0x36;
  memcpy(buf + 64, msg, msgLen);
  sha1(buf, innerLen, inner);
  if (buf != pad) delete[] buf;
  uint8_t outer[64 + 20];
  for (int i = 0; i < 64; i++) outer[i] = k[i] ^ 0x5c;
  memcpy(outer + 64, inner, 20);
  sha1(outer, sizeof(outer), out);
}

static const char* B32 = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

std::string base32Encode(const uint8_t* data, size_t len) {
  std::string s;
  uint32_t buf = 0;
  int bits = 0;
  for (size_t i = 0; i < len; i++) {
    buf = (buf << 8) | data[i];
    bits += 8;
    while (bits >= 5) { s += B32[(buf >> (bits - 5)) & 31]; bits -= 5; }
  }
  if (bits > 0) s += B32[(buf << (5 - bits)) & 31];
  return s;
}

int base32Decode(const char* in, uint8_t* out, size_t maxOut) {
  uint32_t buf = 0;
  int bits = 0;
  size_t n = 0;
  for (const char* p = in; *p; p++) {
    char c = *p;
    if (c == ' ' || c == '=' || c == '-') continue;
    if (c >= 'a' && c <= 'z') c -= 32;
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= '2' && c <= '7') v = c - '2' + 26;
    else return -1;
    buf = (buf << 5) | v;
    bits += 5;
    if (bits >= 8) {
      if (n >= maxOut) return -1;
      out[n++] = (buf >> (bits - 8)) & 0xFF;
      bits -= 8;
    }
  }
  return (int)n;
}

uint32_t hotp(const uint8_t* key, size_t keyLen, uint64_t counter) {
  uint8_t msg[8];
  for (int i = 7; i >= 0; i--) { msg[i] = counter & 0xFF; counter >>= 8; }
  uint8_t h[20];
  hmacSha1(key, keyLen, msg, 8, h);
  int o = h[19] & 0x0F;
  uint32_t bin = ((uint32_t)(h[o] & 0x7F) << 24) | ((uint32_t)h[o + 1] << 16) | ((uint32_t)h[o + 2] << 8) | h[o + 3];
  return bin % 1000000;
}

bool totpVerify(const uint8_t* key, size_t keyLen, uint64_t unixTime, uint32_t code, int64_t* lastStep) {
  int64_t step = (int64_t)(unixTime / 30);
  for (int d = -1; d <= 1; d++) {
    int64_t s = step + d;
    if (s < 0) continue;
    if (lastStep && s <= *lastStep) continue;
    if (hotp(key, keyLen, (uint64_t)s) == code) {
      if (lastStep) *lastStep = s;
      return true;
    }
  }
  return false;
}

bool constTimeEq(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t r = 0;
  for (size_t i = 0; i < n; i++) r |= a[i] ^ b[i];
  return r == 0;
}

std::string toHex(const uint8_t* d, size_t n) {
  static const char* H = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) { s += H[d[i] >> 4]; s += H[d[i] & 15]; }
  return s;
}
