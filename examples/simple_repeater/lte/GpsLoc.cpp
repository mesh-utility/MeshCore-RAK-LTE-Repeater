#include <stdlib.h>
#include "GpsLoc.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const double kEarthR = 6371000.0;
static const double kPi = 3.14159265358979323846;

static double deg2rad(double d) { return d * kPi / 180.0; }

double gpsDistanceM(double lat1, double lon1, double lat2, double lon2) {
  double p1 = deg2rad(lat1);
  double p2 = deg2rad(lat2);
  double dp = deg2rad(lat2 - lat1);
  double dl = deg2rad(lon2 - lon1);
  double a = sin(dp / 2.0) * sin(dp / 2.0) +
             cos(p1) * cos(p2) * sin(dl / 2.0) * sin(dl / 2.0);
  if (a < 0.0) a = 0.0;
  if (a > 1.0) a = 1.0;
  double c = 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
  return kEarthR * c;
}

bool gpsFixQualityOk(float hdop, int sats) {
  return sats >= 4 && hdop > 0.0f && hdop <= 5.0f;
}

bool gpsCoordValid(double lat, double lon) {
  if (!isfinite(lat) || !isfinite(lon)) return false;
  if (lat < -90.0 || lat > 90.0) return false;
  if (lon < -180.0 || lon > 180.0) return false;
  if (fabs(lat) < 1e-6 && fabs(lon) < 1e-6) return false;
  return true;
}

bool gpsShouldApply(GpsApplyKind k, bool haveStored, double storedLat, double storedLon,
                    double lat, double lon, uint32_t moveM, double* distOut) {
  double dist = gpsDistanceM(storedLat, storedLon, lat, lon);
  if (distOut) *distOut = dist;
  if (k == GPS_APPLY_BOOT) return true;
  if (!haveStored) return true;
  return dist > (double)moveM;
}

// No scanf: the nRF52 build links newlib-nano without _scanf_float, so a
// "%lf"/"%f" conversion stops sscanf at the latitude and every fix was rejected.
// Fields are split on commas and converted with strtod/strtol instead.
static bool qgpsCopyField(const char* b, const char* e, char* dst, size_t cap) {
  size_t n = (size_t)(e - b);
  if (n == 0 || n >= cap) return false;
  memcpy(dst, b, n);
  dst[n] = 0;
  return true;
}

static bool qgpsNum(const char* b, const char* e, double* v) {
  char tmp[32];
  if (!qgpsCopyField(b, e, tmp, sizeof(tmp))) return false;
  char* end = nullptr;
  double x = strtod(tmp, &end);
  if (end == tmp) return false;
  while (*end == ' ') end++;
  if (*end) return false;
  *v = x;
  return true;
}

bool gpsParseQgpsloc(const char* resp, GpsFix* out) {
  if (!resp || !out) return false;
  memset(out, 0, sizeof(*out));
  const char* p = strstr(resp, "+QGPSLOC:");
  if (!p) return false;
  p = strchr(p, ':');
  if (!p) return false;
  p++;
  while (*p == ' ') p++;
  int n = 0;
  while (n < 11) {
    const char* e = p;
    while (*e && *e != ',' && *e != '\r' && *e != '\n') e++;
    double v = 0;
    bool ok;
    if (n == 0) ok = qgpsCopyField(p, e, out->utc, sizeof(out->utc));
    else if (n == 9) ok = qgpsCopyField(p, e, out->date, sizeof(out->date));
    else ok = qgpsNum(p, e, &v);
    if (!ok) break;
    switch (n) {
      case 1: out->lat = v; break;
      case 2: out->lon = v; break;
      case 3: out->hdop = (float)v; break;
      case 4: out->alt = (float)v; break;
      case 5: out->fix = (int)v; break;
      case 6: out->cog = (float)v; break;
      case 7: out->spkm = (float)v; break;
      case 8: out->spkn = (float)v; break;
      case 10: out->sats = (int)v; break;
      default: break;
    }
    n++;
    if (*e != ',') break;
    p = e + 1;
  }
  out->nfields = n;
  if (n < 6) return false;
  if (n < 11) out->sats = 0;
  return true;
}

uint32_t gpsIntervalMs(uint32_t hours) {
  if (hours > 168) hours = 168;
  if (hours == 0) return 0;
  return hours * 3600000UL;
}

static double wrapLon(double lon) {
  if (lon >= -180.0 && lon <= 180.0) return lon;
  lon = fmod(lon + 180.0, 360.0);
  if (lon < 0.0) lon += 360.0;
  lon -= 180.0;
  if (lon > 180.0) lon = 180.0;
  if (lon < -180.0) lon = -180.0;
  return lon;
}

bool gpsCoarseSnap(double lat, double lon, uint32_t gridM, double* clat, double* clon) {
  if (!clat || !clon) return false;
  if (!isfinite(lat) || !isfinite(lon)) return false;
  if (gridM == 0) gridM = 1;
  if (lat > 90.0) lat = 90.0;
  if (lat < -90.0) lat = -90.0;
  lon = wrapLon(lon);

  double latStep = (double)gridM / 111320.0;
  if (!(latStep > 0.0) || !isfinite(latStep)) return false;
  double latIdx = floor(lat / latStep);
  double coarseLat = (latIdx + 0.5) * latStep;
  if (coarseLat > 90.0) coarseLat = 90.0;
  if (coarseLat < -90.0) coarseLat = -90.0;

  double c = cos(coarseLat * kPi / 180.0);
  if (c < 0.01) c = 0.01;
  double lonStep = latStep / c;
  if (!(lonStep > 0.0) || !isfinite(lonStep)) return false;
  double lonIdx = floor(lon / lonStep);
  double coarseLon = (lonIdx + 0.5) * lonStep;
  coarseLon = wrapLon(coarseLon);
  if (!isfinite(coarseLat) || !isfinite(coarseLon)) return false;
  *clat = coarseLat;
  *clon = coarseLon;
  return true;
}

bool gpsCoarseSame(double a, double b) {
  if (!isfinite(a) || !isfinite(b)) return false;
  return fabs(a - b) <= 1e-6;
}
