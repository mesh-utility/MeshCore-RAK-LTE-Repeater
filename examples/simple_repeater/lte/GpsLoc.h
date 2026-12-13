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

// Deterministic snap to the center of a fixed grid cell. No randomness.
// latStep = gridM/111320 deg. Lon step uses cos(snapped lat) only, and is at
// least latStep/0.01 so the poles stay finite. Every point in one cell yields
// the same output. Lat is clamped to +-90. Lon is wrapped into +-180.
// gridM == 0 is treated as 1. Returns false on null outputs or non-finite input.
bool gpsCoarseSnap(double lat, double lon, uint32_t gridM, double* clat, double* clon);
// True when both values are finite and |a-b| <= 1e-6 degrees.
bool gpsCoarseSame(double a, double b);
// Exact GNSS for CLI replies: USB serial (remote=false), a dashboard cli job
// (workerCli), or an authenticated mesh admin (adminAuth). Mesh adverts stay
// coarse. Do not infer admin from remote or from a null sender.
inline bool gpsExactAllowed(bool remote, bool workerCli, bool adminAuth) {
  return !remote || workerCli || adminAuth;
}
