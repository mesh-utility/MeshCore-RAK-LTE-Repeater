#pragma once

#include <stdint.h>

// Pure GPS auto-location helpers. C++11, no Arduino.
// Host-tested by tools/rak-lte/test_gpsloc.cpp.

struct GpsFix {
  double lat;
  double lon;
  float hdop;
  float alt;
  int fix;
  float cog;
  float spkm;
  float spkn;
  int sats;
  int nfields;
  char utc[20];
  char date[20];
};

enum GpsApplyKind { GPS_APPLY_BOOT, GPS_APPLY_PERIODIC };

double gpsDistanceM(double lat1, double lon1, double lat2, double lon2);
bool gpsFixQualityOk(float hdop, int sats);
bool gpsCoordValid(double lat, double lon);
bool gpsShouldApply(GpsApplyKind k, bool haveStored, double storedLat, double storedLon,
                    double lat, double lon, uint32_t moveM, double* distOut);
// Parse "+QGPSLOC: utc,lat,lon,hdop,alt,fix,cog,spkm,spkn,date,nsat".
// Succeeds with at least 6 fields (bench). nsat missing => sats=0, nfields<11.
// Auto-location requires nfields==11 and gpsFixQualityOk.
bool gpsParseQgpsloc(const char* resp, GpsFix* out);
uint32_t gpsIntervalMs(uint32_t hours);
// True when body is "<pass> loc|gps|locate" (pass exact, non-empty; verb case-insensitive).
bool gpsLocSmsMatch(const char* pass, const char* body);
