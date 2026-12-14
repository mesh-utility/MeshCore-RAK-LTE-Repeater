#pragma once

// Remote command allowlist for portal check-in and fast-poll replies.
// No Arduino types. Call this on the raw command text before the dispatcher.
// Match is exact: case, spaces, and a trailing character all matter.
// A false result is acked as "Err - not allowed remotely".

#include <stddef.h>
#include <stdint.h>

// True only for the portal allowlist, plus the existing locate aliases gps and loc.
bool remoteCmdAllowed(const char* cmd);

struct LteCmdLine {
  char id[24];
  char text[120];
};

// Split a commands GET body into id<TAB>text lines. Skips blanks, '+', '{',
// OK, CONNECT, and HTTP/ lines. At most maxN items (the portal sends 6).
// Returns the count. A null body or out yields 0.
int lteParseCommandLines(const char* body, LteCmdLine* out, int maxN);
