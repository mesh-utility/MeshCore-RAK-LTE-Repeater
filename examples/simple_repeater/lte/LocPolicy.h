#pragma once

// Check-in location policy. No Arduino types. Host tests include this header.
//
// hidden  (aliases: none)   no coordinates in the status JSON
// coarse                    lat/lon rounded to 0.01 deg, half away from zero
// precise (aliases: exact)  six decimal places, the previous exact output
//
// lteLocCoordJson writes a fragment with no leading comma:
//   "lat":1.01,"lon":-2.50
// Hidden writes an empty string and returns 0. A too-small buffer returns -1.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum class LteLocPolicy : uint8_t { Hidden = 0, Coarse = 1, Precise = 2 };

inline const char* lteLocName(LteLocPolicy p) {
  if (p == LteLocPolicy::Coarse) return "coarse";
  if (p == LteLocPolicy::Precise) return "precise";
  return "hidden";
}

// Canonical names, plus none=hidden and exact=precise. Anything else is false.
inline bool lteLocParse(const char* s, LteLocPolicy* out) {
  if (!s || !out) return false;
  if (strcmp(s, "hidden") == 0 || strcmp(s, "none") == 0) {
    *out = LteLocPolicy::Hidden;
    return true;
  }
  if (strcmp(s, "coarse") == 0) {
    *out = LteLocPolicy::Coarse;
    return true;
  }
  if (strcmp(s, "precise") == 0 || strcmp(s, "exact") == 0) {
    *out = LteLocPolicy::Precise;
    return true;
  }
  return false;
}

// Round half away from zero to 0.01 degrees. Thousandths are taken first so a
// value that is just under an exact x.xx5 in IEEE (1.005 is 1.004999...) still
// rounds away from zero. Zero is printed as 0.00 with no sign.
inline int lteLocFormatDeg(double deg, char* out, size_t cap) {
  if (!out || cap < 2) return -1;
  int neg = deg < 0.0;
  double a = neg ? -deg : deg;
  unsigned long long milli = (unsigned long long)(a * 1000.0 + 0.5);
  unsigned long long centi = milli / 10ULL;
  if ((milli % 10ULL) >= 5ULL) centi++;
  if (centi == 0) neg = 0;
  unsigned long whole = (unsigned long)(centi / 100ULL);
  unsigned long frac = (unsigned long)(centi % 100ULL);
  int n;
  if (neg) n = snprintf(out, cap, "-%lu.%02lu", whole, frac);
  else n = snprintf(out, cap, "%lu.%02lu", whole, frac);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

// Empty string for hidden. Otherwise "lat":..,"lon":.. with no leading comma.
inline int lteLocCoordJson(LteLocPolicy pol, double lat, double lon, char* out, size_t cap) {
  if (!out || cap == 0) return -1;
  out[0] = 0;
  if (pol == LteLocPolicy::Hidden) return 0;
  if (pol == LteLocPolicy::Precise) {
    int n = snprintf(out, cap, "\"lat\":%.6f,\"lon\":%.6f", lat, lon);
    if (n < 0 || (size_t)n >= cap) return -1;
    return n;
  }
  char ls[24];
  char os[24];
  if (lteLocFormatDeg(lat, ls, sizeof(ls)) < 0) return -1;
  if (lteLocFormatDeg(lon, os, sizeof(os)) < 0) return -1;
  int n = snprintf(out, cap, "\"lat\":%s,\"lon\":%s", ls, os);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

// Compact v2 status JSON coordinate fragment: "la":..,"lo":.. with no leading comma.
inline int lteLocCoordJsonV2(LteLocPolicy pol, double lat, double lon, char* out, size_t cap) {
  if (!out || cap == 0) return -1;
  out[0] = 0;
  if (pol == LteLocPolicy::Hidden) return 0;
  if (pol == LteLocPolicy::Precise) {
    int n = snprintf(out, cap, "\"la\":%.6f,\"lo\":%.6f", lat, lon);
    if (n < 0 || (size_t)n >= cap) return -1;
    return n;
  }
  char ls[24];
  char os[24];
  if (lteLocFormatDeg(lat, ls, sizeof(ls)) < 0) return -1;
  if (lteLocFormatDeg(lon, os, sizeof(os)) < 0) return -1;
  int n = snprintf(out, cap, "\"la\":%s,\"lo\":%s", ls, os);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}
