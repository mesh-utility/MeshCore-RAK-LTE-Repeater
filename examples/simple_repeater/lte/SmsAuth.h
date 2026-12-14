#pragma once

// HMAC-SHA512 SMS commands. C++11, no Arduino.
// MAC is the first 16 hex chars of HMAC-SHA512(key, "rak|" + counter + "|" + cmd).
// sha512 is the one in lib/ed25519. Host-tested.

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define SMS_AUTH_MAC_HEX 16
#define SMS_AUTH_MAX_BODY 160
#define SMS_AUTH_KEY_MIN 16
#define SMS_AUTH_KEY_MAX 64

enum SmsCmd : uint8_t {
  SMS_CMD_NONE = 0,
  SMS_CMD_UPDATE_CHECK,
  SMS_CMD_UPDATE_START,
  SMS_CMD_CHECKIN,
  SMS_CMD_LOC,
  SMS_CMD_AUTO_ON,
  SMS_CMD_AUTO_OFF
};

enum SmsAuthErr : uint8_t {
  SMS_AUTH_OK = 0,
  SMS_AUTH_FORMAT,
  SMS_AUTH_LONG,
  SMS_AUTH_CMD,
  SMS_AUTH_MAC,
  SMS_AUTH_REPLAY,
  SMS_AUTH_OVERFLOW,
  SMS_AUTH_KEY
};

struct SmsAuthResult {
  SmsAuthErr err;
  SmsCmd cmd;
  uint32_t counter;
  char cmd_text[24];
};

// key is the raw secret (not hex), 16..64 bytes. lastCounter is the last
// accepted counter. A counter must be strictly greater. The counter digits
// in the body are the digits in the HMAC input (no re-canonicalising of
// leading zeros). The command is lowercased and internal whitespace collapsed
// before the MAC is checked, so "UPDATE  START" matches "update start".
bool smsAuthCheck(const char* body, const char* key, size_t keyLen, uint32_t lastCounter,
                  SmsAuthResult* out);

// Canonical command text for a known command, or null.
const char* smsAuthCmdText(SmsCmd cmd);

// First 16 lowercase hex chars. cmdText must already be canonical.
// Returns false if the key length is outside 16..64.
bool smsAuthMac(const char* key, size_t keyLen, const char* counterDigits, const char* cmdText,
                char macHex[SMS_AUTH_MAC_HEX + 1]);
