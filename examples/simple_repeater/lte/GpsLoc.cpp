#include "GpsLoc.h"

#include <ctype.h>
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

bool gpsParseQgpsloc(const char* resp, GpsFix* out) {
  if (!resp || !out) return false;
  memset(out, 0, sizeof(*out));
  const char* p = strstr(resp, "+QGPSLOC:");
  if (!p) return false;
  p = strchr(p, ':');
  if (!p) return false;
  p++;
  int n = sscanf(p, " %19[^,],%lf,%lf,%f,%f,%d,%f,%f,%f,%19[^,],%d",
                 out->utc, &out->lat, &out->lon, &out->hdop, &out->alt, &out->fix,
                 &out->cog, &out->spkm, &out->spkn, out->date, &out->sats);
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

static bool verbIsLoc(const char* v) {
  char buf[12];
  size_t n = 0;
  while (v[n] && n < sizeof(buf) - 1) {
    char c = v[n];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (!((c >= 'a' && c <= 'z') || c == 0)) {
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') break;
      return false;
    }
    buf[n++] = c;
  }
  buf[n] = 0;
  if (v[n] != 0 && v[n] != ' ' && v[n] != '\t' && v[n] != '\r' && v[n] != '\n') return false;
  return strcmp(buf, "loc") == 0 || strcmp(buf, "gps") == 0 || strcmp(buf, "locate") == 0;
}

bool gpsLocSmsMatch(const char* pass, const char* body) {
  if (!pass || !pass[0] || !body) return false;
  size_t pn = strlen(pass);
  if (strncmp(body, pass, pn) != 0) return false;
  if (body[pn] != ' ') return false;
  const char* v = body + pn + 1;
  while (*v == ' ' || *v == '\t') v++;
  if (*v == 0) return false;
  return verbIsLoc(v);
}
