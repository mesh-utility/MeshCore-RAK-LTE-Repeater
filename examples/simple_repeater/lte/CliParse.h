#pragma once

// Shared CLI value checks. Error text stays with the caller ("Err - ...").
// Whole tokens only: trailing junk fails. Spaces around the token are skipped.

#include <stdlib.h>
#include <string.h>

inline const char* cliSkipSp(const char* s) {
  if (!s) return s;
  while (*s == ' ' || *s == '\t') s++;
  return s;
}

// none, clear, "-", or empty. Used to clear a write-only value.
inline bool cliIsNoneClear(const char* s) {
  s = cliSkipSp(s);
  if (!s || !*s) return true;
  return strcmp(s, "none") == 0 || strcmp(s, "clear") == 0 || strcmp(s, "-") == 0;
}

inline bool cliParseOnOff(const char* s, int* on) {
  if (!on) return false;
  s = cliSkipSp(s);
  if (!s) return false;
  if (strcmp(s, "on") == 0) {
    *on = 1;
    return true;
  }
  if (strcmp(s, "off") == 0) {
    *on = 0;
    return true;
  }
  return false;
}

// Whole decimal in [lo, hi]. A leading minus is rejected. Trailing spaces are ok.
inline bool cliParseLong(const char* s, long lo, long hi, long* out) {
  if (!out) return false;
  s = cliSkipSp(s);
  if (!s || *s < '0' || *s > '9') return false;
  char* end = nullptr;
  long v = strtol(s, &end, 10);
  if (end == s || !end) return false;
  while (*end == ' ' || *end == '\t') end++;
  if (*end) return false;
  if (v < lo || v > hi) return false;
  *out = v;
  return true;
}

// Case-insensitive ASCII compare for short CLI preset names.
inline bool cliEqNoCase(const char* a, const char* b) {
  if (!a || !b) return false;
  while (*a && *b) {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
    if (ca != cb) return false;
    a++;
    b++;
  }
  return *a == 0 && *b == 0;
}

// Resolve short APN preset names (1nce -> sensor.net, simbase -> simbase,
// hologram -> hologram, auto -> auto). Full APN strings, custom APNs, and blank pass through unchanged.
// "auto" (or blank) lets the firmware pick the APN from the SIM ICCID prefix (ApnAuto.h).
inline const char* lteResolveApnPreset(const char* apn) {
  if (!apn || !*apn) return apn;
  if (cliEqNoCase(apn, "1nce")) return "sensor.net";
  if (cliEqNoCase(apn, "auto")) return "auto";
  if (cliEqNoCase(apn, "simbase")) return "simbase";
  if (cliEqNoCase(apn, "hologram")) return "hologram";
  return apn;
}
