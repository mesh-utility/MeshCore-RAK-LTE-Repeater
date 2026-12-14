#pragma once

// Enrollment wire helpers. No Arduino types.
// POST /enroll body is key=value lines. The reply is id= / token= lines,
// optionally wrapped in an HTTP response. hw is the first 16 hex chars of
// SHA-256 over the 8 little-endian bytes of the nRF52840 DEVICEID.

#include <stddef.h>
#include <stdint.h>

// 16 lowercase hex chars plus a NUL. deviceId is exactly 8 bytes.
void lteHwId(const uint8_t deviceId[8], char out[17]);

// ^[A-Za-z0-9_-]{20,64}$
bool lteEnrollKeyOk(const char* s);

// Device id the rest of the firmware will store: 1..32, first [a-z0-9],
// then [a-z0-9-]. This is the portal's ^[a-z0-9-]{1,32}$ except a leading hyphen.
bool lteDeviceIdOk(const char* s);

// Exactly 43 chars of [A-Za-z0-9_-] (enroll reply token).
bool lteToken43(const char* s);

// Writes hw, optional iccid, ver, build. Returns length, or -1 if it does not fit.
int lteBuildEnrollBody(char* dst, size_t cap, const char* hw, const char* iccid,
                       const char* ver, const char* build);

// True only when both id and token are present and valid. Extra lines are ignored.
// Accepts a bare body or a full HTTP response (headers end at a blank line).
bool lteParseEnrollReply(const char* body, char* id, size_t idCap, char* token, size_t tokCap);

// Pull an ICCID out of an AT+QCCID response (or a bare number). One trailing
// F is dropped. 18..22 digits, matching the portal's normIccid.
bool lteParseIccid(const char* text, char* out, size_t cap);

// AT+QGDCNT? -> +QGDCNT: <tx>,<rx>. False if the line is missing.
bool lteParseQgdcnt(const char* text, unsigned long* tx, unsigned long* rx);

// none, "-", clear, empty, or null. These clear the stored enroll key.
// They are not valid keys (lteEnrollKeyOk is false for all of them).
bool lteEnrollClearValue(const char* s);

// Milliseconds from boot until the first check-in attempt.
// Pending enroll (key stored, no token) is 10 s. Otherwise 60 s.
uint32_t lteBootDelayMs(int enrollPending);

// Retry delay while enroll is pending and the portal has not answered.
// fails is the failure count before it is incremented (0 = first failure):
// 30 s, 60 s, 2 min, 5 min, then every 5 min. Not the lte.interval ladder.
uint32_t lteEnrollFastDelayMs(unsigned fails);
