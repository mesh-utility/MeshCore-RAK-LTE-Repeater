#include "ClockSync.h"

#include <string.h>

static bool isLeap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

uint32_t csEpoch(int year, int month, int day, int hour, int minute, int second) {
  static const uint8_t dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (year < 2000 || year > 2099 || month < 1 || month > 12) return 0;
  int maxd = dim[month - 1] + ((month == 2 && isLeap(year)) ? 1 : 0);
  if (day < 1 || day > maxd) return 0;
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60) return 0;
  uint32_t days = 0;
  for (int y = 1970; y < year; y++) days += isLeap(y) ? 366 : 365;
  for (int m = 1; m < month; m++) days += dim[m - 1] + ((m == 2 && isLeap(year)) ? 1 : 0);
  days += (uint32_t)(day - 1);
  return days * 86400UL + (uint32_t)hour * 3600UL + (uint32_t)minute * 60UL + (uint32_t)second;
}

// n decimal digits at p; false on any non-digit.
static bool digits(const char* p, int n, int* out) {
  int v = 0;
  for (int i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '9') return false;
    v = v * 10 + (p[i] - '0');
  }
  *out = v;
  return true;
}

bool csParseGps(const char* utc, const char* date, uint32_t* out) {
  if (out) *out = 0;
  if (!utc || !date || !out) return false;
  int hh, mi, ss, dd, mo, yy;
  if (!digits(utc, 2, &hh) || !digits(utc + 2, 2, &mi) || !digits(utc + 4, 2, &ss)) return false;
  // after hhmmss: end, or '.' followed by digits only
  const char* t = utc + 6;
  if (*t == '.') {
    t++;
    while (*t >= '0' && *t <= '9') t++;
  }
  if (*t != 0) return false;
  if (strlen(date) != 6) return false;
  if (!digits(date, 2, &dd) || !digits(date + 2, 2, &mo) || !digits(date + 4, 2, &yy)) return false;
  // 2-digit year: 00..79 = 20yy, 80..99 = 19yy (modem default 80/01/06 = 1980, rejected)
  uint32_t e = csEpoch((yy >= 80 ? 1900 : 2000) + yy, mo, dd, hh, mi, ss);
  if (e == 0) return false;
  *out = e;
  return true;
}

bool csParseNet(const char* resp, uint32_t* out) {
  if (out) *out = 0;
  if (!resp || !out) return false;
  const char* p = strstr(resp, "+QLTS:");
  if (!p) p = strstr(resp, "+CCLK:");
  if (!p) return false;
  p = strchr(p, '"');
  if (!p) return false;
  p++;
  int year, mo, dd, hh, mi, ss, tz;
  if (digits(p, 4, &year) && p[4] == '/') {
    p += 5;
  } else if (digits(p, 2, &year) && p[2] == '/') {
    year += (year >= 80) ? 1900 : 2000;   // modem default "80/01/06" is 1980
    p += 3;
  } else {
    return false;
  }
  if (!digits(p, 2, &mo) || p[2] != '/' || !digits(p + 3, 2, &dd) || p[5] != ',') return false;
  p += 6;
  if (!digits(p, 2, &hh) || p[2] != ':' || !digits(p + 3, 2, &mi) || p[5] != ':' ||
      !digits(p + 6, 2, &ss)) return false;
  p += 8;
  int sign = 0;
  if (*p == '+') sign = 1;
  else if (*p == '-') sign = -1;
  tz = 0;
  if (sign != 0) {
    p++;
    int n = 0;
    while (p[n] >= '0' && p[n] <= '9' && n < 3) n++;
    if (n == 0 || !digits(p, n, &tz) || tz > 56) return false;
    p += n;
  }
  if (*p != '"' && *p != ',') return false;
  uint32_t e = csEpoch(year, mo, dd, hh, mi, ss);
  if (e == 0) return false;
  long off = (long)sign * (long)tz * 900L;
  if (off > 0 && (uint32_t)off > e) return false;
  *out = (uint32_t)((long long)e - off);
  return true;
}

bool csClockValid(uint32_t epoch) { return epoch >= CS_MIN_VALID_EPOCH; }

CsDecision csDecide(CsSource src, uint32_t clockNow, uint32_t candidate, bool autoOn,
                    bool manualSet, uint32_t maxStep) {
  if (!autoOn) return CS_SKIP_OFF;
  // 2100-01-01 = 4102444800
  if (candidate < CS_MIN_VALID_EPOCH || candidate >= 4102444800UL) return CS_SKIP_BADTIME;
  if (!csClockValid(clockNow)) return CS_SET;
  if (src == CS_SRC_NET) return CS_SKIP_VALID;
  long long d = (long long)candidate - (long long)clockNow;
  if (d < 0) d = -d;
  if (d <= CS_GPS_TOLERANCE_S) return CS_SKIP_CLOSE;
  if (manualSet) return CS_SKIP_MANUAL;
  if (maxStep > 0 && d > (long long)maxStep) return CS_SKIP_GUARD;
  return CS_SET;
}

const char* csDecisionText(CsDecision d) {
  switch (d) {
    case CS_SET: return "set";
    case CS_SKIP_OFF: return "off";
    case CS_SKIP_BADTIME: return "bad time";
    case CS_SKIP_CLOSE: return "in sync";
    case CS_SKIP_VALID: return "clock valid";
    case CS_SKIP_MANUAL: return "hand-set";
    case CS_SKIP_GUARD: return "guard";
  }
  return "?";
}
