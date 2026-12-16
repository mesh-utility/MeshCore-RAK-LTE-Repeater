#pragma once

// Remote command allowlist for portal check-in replies.
// No Arduino types. Call this on the raw command text before the dispatcher.
// Match is exact: case, spaces, and a trailing character all matter.
// A false result is acked as "Err - not allowed remotely".

#include <stddef.h>
#include <stdint.h>

// True for the portal allowlist: the fixed portal commands, the locate aliases
// gps and loc, and "cli <repeater CLI>" when remoteCliAllowed() accepts the rest.
bool remoteCmdAllowed(const char* cmd);

// The portal repeater CLI (text after "cli "). Read-only commands, safe mesh
// and LTE settings, update check/start/status, and "lte at" / "lte at! <sec>"
// with an AT command remoteAtAllowed() accepts. Never: update key, update or
// check-in URL, TLS, token, enroll key, lte off, modem reset, erase, factory
// reset, unsigned local update, passwords, private key, or exact position.
bool remoteCliAllowed(const char* rest);

// Longest AT wait the portal may ask for with "lte at! <sec>". The check-in
// session holds the modem while the command runs.
enum { REMOTE_AT_MAX_SEC = 60 };

// One modem AT command from the portal (no "lte at" prefix). Query and test
// forms (?, =?) plus a short list of harmless execute/set commands. Refused:
// anything that powers the modem off or resets it (CFUN set, QPOWD, ATZ, AT&F),
// erases or writes modem files/NV (QFDEL, QPRTPARA, AT&W), modem firmware
// download, sleep/PSM changes, UART/echo changes, PIN/lock changes, APN/PDP/
// socket/TLS writes, ICCID reads, and GNSS/position commands. One command only.
bool remoteAtAllowed(const char* at);

// In place, for text going back to the portal: a decimal number with 4 or more
// digits after the point (a coordinate or ddmm.mmmm) becomes "[pos]", and a
// digit run of 15 or more (ICCID, IMSI-like) keeps only its last 4 digits.
void remoteRedact(char* s, size_t cap);

struct LteCmdLine {
  char id[24];
  char text[120];
};

// Split a commands GET body into id<TAB>text lines. Skips blanks, '+', '{',
// OK, CONNECT, and HTTP/ lines. At most maxN items (the portal sends 6).
// Returns the count. A null body or out yields 0.
int lteParseCommandLines(const char* body, LteCmdLine* out, int maxN);
