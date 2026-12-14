#pragma once

#include <stdint.h>

// Pure clock auto-set helpers. C++11, no Arduino.
// Host-tested by tools/rak-lte/test_clocksync.cpp.
//
// The RAK4631 has no RTC battery, so the mesh clock is back in 2024 after every
// reboot. A modem GNSS fix (+QGPSLOC) or modem network time (+QLTS / +CCLK) can set it.

// 2025-01-01T00:00:00Z. A clock below this counts as unset; a source below it is invalid.
#define CS_MIN_VALID_EPOCH 1735689600UL
// GPS corrects a valid clock only when it is off by more than this many seconds.
#define CS_GPS_TOLERANCE_S 60L

enum CsSource { CS_SRC_GPS = 0, CS_SRC_NET = 1 };

enum CsDecision {
  CS_SET = 0,
  CS_SKIP_OFF,       // lte.clock.auto off
  CS_SKIP_BADTIME,   // candidate below 2025 or above 2099
  CS_SKIP_CLOSE,     // GPS within CS_GPS_TOLERANCE_S of the clock
  CS_SKIP_VALID,     // network time, clock already valid (GPS wins, network only fills an unset clock)
  CS_SKIP_MANUAL,    // clock was set by hand this boot; not fought
  CS_SKIP_GUARD      // GPS_GUARD step limit exceeded on a valid clock
};

// Days-from-civil epoch. 0 when a field is out of range (year 2000..2099).
uint32_t csEpoch(int year, int month, int day, int hour, int minute, int second);
// +QGPSLOC fields: utc "hhmmss[.sss]" and date "ddmmyy" (2-digit year 00..79 = 20yy, 80..99 = 19yy). 0 fraction ignored.
bool csParseGps(const char* utc, const char* date, uint32_t* out);
// "+QLTS: \"yyyy/MM/dd,hh:mm:ss+zz,d\"" or "+CCLK: \"yy/MM/dd,hh:mm:ss+zz\"".
// zz is local offset in quarter hours (3GPP: includes DST); UTC = local - zz*15 min.
// The trailing DST flag is ignored. Returns false when the reply has no usable time.
bool csParseNet(const char* resp, uint32_t* out);
bool csClockValid(uint32_t epoch);
// maxStep: 0 = no limit, else the most a valid clock may be moved by GPS (GPS_GUARD).
CsDecision csDecide(CsSource src, uint32_t clockNow, uint32_t candidate, bool autoOn,
                    bool manualSet, uint32_t maxStep);
const char* csDecisionText(CsDecision d);
