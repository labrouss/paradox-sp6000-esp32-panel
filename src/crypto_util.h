#pragma once
// Portable crypto helpers (no platform dependencies) so they can be unit-tested on a PC.
#include <stddef.h>
#include <stdint.h>
#include <string>

void sha1(const uint8_t* data, size_t len, uint8_t out[20]);
void hmacSha1(const uint8_t* key, size_t keyLen, const uint8_t* msg, size_t msgLen, uint8_t out[20]);

std::string base32Encode(const uint8_t* data, size_t len);
// Returns decoded length or -1 on invalid input. Ignores spaces, '=' and case.
int base32Decode(const char* in, uint8_t* out, size_t maxOut);

// RFC 4226 / 6238: 6-digit code for a given 30 s step counter.
uint32_t hotp(const uint8_t* key, size_t keyLen, uint64_t counter);
// Accepts codes from step-1 .. step+1. Rejects any step <= *lastStep (replay). Updates *lastStep.
bool totpVerify(const uint8_t* key, size_t keyLen, uint64_t unixTime, uint32_t code, int64_t* lastStep);

bool constTimeEq(const uint8_t* a, const uint8_t* b, size_t n);
std::string toHex(const uint8_t* d, size_t n);
