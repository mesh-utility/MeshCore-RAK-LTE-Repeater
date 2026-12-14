#include "GpsLoc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static int gFail = 0;

static void pass(const char* name) { std::printf("PASS %s\n", name); }

static void fail(const char* name, const char* why) {
  std::printf("FAIL %s: %s\n", name, why);
  gFail = 1;
}

static bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

static void expect(const char* name, bool ok) {
  if (ok) pass(name);
  else fail(name, "check");
}

int main() {
  // 0.001 deg latitude ~ 111.195 m at R=6371000.
  {
    double d = gpsDistanceM(0.0, 0.0, 0.001, 0.0);
    if (near(d, 111.195, 0.05)) pass("dist 0.001deg lat ~111m");
    else {
      char b[80];
      std::snprintf(b, sizeof(b), "got %.4f", d);
      fail("dist 0.001deg lat ~111m", b);
    }
  }
  {
    double d = gpsDistanceM(51.5, -0.1, 51.5, -0.1);
    if (d == 0.0) pass("same point = 0");
    else {
      char b[80];
      std::snprintf(b, sizeof(b), "got %.6f", d);
      fail("same point = 0", b);
    }
  }
  {
    double under = gpsDistanceM(0.0, 0.0, 200.0 / 111194.92664455873, 0.0);
    // 199 m: just under 200
    double d199 = gpsDistanceM(0.0, 0.0, 0.00179, 0.0);
    double d201 = gpsDistanceM(0.0, 0.0, 0.00181, 0.0);
    (void)under;
    if (d199 < 200.0 && d201 > 200.0) pass("200m threshold edges");
    else {
      char b[80];
      std::snprintf(b, sizeof(b), "199->%.2f 201->%.2f", d199, d201);
      fail("200m threshold edges", b);
    }
    double dist = 0;
    bool a_under = gpsShouldApply(GPS_APPLY_PERIODIC, true, 0.0, 0.0, 0.00179, 0.0, 200, &dist);
    bool a_over = gpsShouldApply(GPS_APPLY_PERIODIC, true, 0.0, 0.0, 0.00181, 0.0, 200, &dist);
    if (!a_under && a_over) pass("periodic apply 200m edges");
    else fail("periodic apply 200m edges", a_under ? "under applied" : "over skipped");
  }
  {
    double d = gpsDistanceM(0.0, 179.9, 0.0, -179.9);
    if (d > 0.0 && d < 30000.0) pass("antimeridian small");
    else {
      char b[80];
      std::snprintf(b, sizeof(b), "got %.1f", d);
      fail("antimeridian small", b);
    }
  }
  {
    double d = gpsDistanceM(90.0, 0.0, 90.0, 180.0);
    if (d < 2.0) pass("poles same point");
    else {
      char b[80];
      std::snprintf(b, sizeof(b), "got %.3f", d);
      fail("poles same point", b);
    }
  }

  if (gpsFixQualityOk(5.0f, 4)) pass("quality hdop 5.0 sats 4 ok");
  else fail("quality hdop 5.0 sats 4 ok", "rejected");
  if (!gpsFixQualityOk(5.1f, 4)) pass("quality hdop 5.1 bad");
  else fail("quality hdop 5.1 bad", "accepted");
  if (!gpsFixQualityOk(1.0f, 3)) pass("quality sats 3 bad");
  else fail("quality sats 3 bad", "accepted");
  if (gpsFixQualityOk(1.0f, 4)) pass("quality sats 4 ok");
  else fail("quality sats 4 ok", "rejected");
  if (!gpsFixQualityOk(0.0f, 8)) pass("quality hdop 0 bad");
  else fail("quality hdop 0 bad", "accepted");

  if (!gpsCoordValid(0.0, 0.0)) pass("coord 0/0 invalid");
  else fail("coord 0/0 invalid", "accepted");
  if (!gpsCoordValid(91.0, 0.0)) pass("coord lat 91 invalid");
  else fail("coord lat 91 invalid", "accepted");
  if (!gpsCoordValid(0.0, 181.0)) pass("coord lon 181 invalid");
  else fail("coord lon 181 invalid", "accepted");
  if (gpsCoordValid(37.7749, -122.4194)) pass("coord SF valid");
  else fail("coord SF valid", "rejected");

  {
    double dist = -1;
    bool a = gpsShouldApply(GPS_APPLY_BOOT, true, 37.0, -122.0, 37.0, -122.0, 200, &dist);
    if (a && dist == 0.0) pass("boot always apply");
    else fail("boot always apply", a ? "dist" : "false");
  }
  {
    double dist = -1;
    bool a = gpsShouldApply(GPS_APPLY_PERIODIC, false, 0.0, 0.0, 37.7, -122.4, 200, &dist);
    if (a) pass("periodic 0/0 stored apply");
    else fail("periodic 0/0 stored apply", "false");
    bool have = gpsCoordValid(0.0, 0.0);
    a = gpsShouldApply(GPS_APPLY_PERIODIC, have, 0.0, 0.0, 10.0, 10.0, 200, &dist);
    if (a && !have) pass("haveStored = gpsCoordValid(0/0) is false");
    else fail("haveStored = gpsCoordValid(0/0) is false", "mismatch");
  }
  {
    double dist = -1;
    bool a = gpsShouldApply(GPS_APPLY_PERIODIC, true, 37.7749, -122.4194, 37.7749, -122.4194, 200,
                            &dist);
    if (!a && dist == 0.0) pass("periodic same point unchanged");
    else fail("periodic same point unchanged", a ? "applied" : "dist");
  }

  if (gpsIntervalMs(0) == 0) pass("interval 0 => 0");
  else fail("interval 0 => 0", "nonzero");
  if (gpsIntervalMs(12) == 12UL * 3600000UL) pass("interval 12h");
  else fail("interval 12h", "wrong ms");
  if (gpsIntervalMs(200) == 168UL * 3600000UL) pass("interval clamp 168");
  else fail("interval clamp 168", "wrong ms");

  {
    GpsFix f;
    const char* line =
        "+QGPSLOC: 121314.0,31.222516,-122.419400,1.5,31.2,2,0.00,0.0,0.0,131220,8";
    if (!gpsParseQgpsloc(line, &f)) fail("parse real QGPSLOC", "false");
    else if (f.nfields != 11) fail("parse real QGPSLOC", "nfields");
    else if (!near(f.lat, 31.222516, 1e-6) || !near(f.lon, -122.419400, 1e-6))
      fail("parse real QGPSLOC", "lat/lon");
    else if (f.sats != 8 || !near(f.hdop, 1.5, 0.05)) fail("parse real QGPSLOC", "hdop/sats");
    else pass("parse real QGPSLOC neg lon");
  }
  {
    GpsFix f;
    const char* wrap =
        "AT+QGPSLOC=2\r\n+QGPSLOC: 120653.0,51.507400,-0.127800,0.9,15.5,2,10.0,1.1,0.6,110423,12\r\nOK\r\n";
    if (!gpsParseQgpsloc(wrap, &f) || f.nfields != 11 || f.sats != 12)
      fail("parse wrapped QGPSLOC", "fail");
    else pass("parse wrapped QGPSLOC");
  }
  {
    GpsFix f;
    const char* miss = "+QGPSLOC: 121314.0,31.22,-122.42,1.5,10.0,2";
    if (!gpsParseQgpsloc(miss, &f)) fail("parse missing fields", "false");
    else if (f.nfields < 6 || f.nfields >= 11) fail("parse missing fields", "nfields");
    else if (f.sats != 0) fail("parse missing fields", "sats not 0");
    else pass("parse missing fields sats=0");
  }
  {
    GpsFix f;
    if (gpsParseQgpsloc("+CME ERROR: 516", &f)) fail("parse no QGPSLOC", "true");
    else pass("parse no QGPSLOC");
  }

  if (gpsCoarseSame(1.0, 1.0 + 1e-6) && !gpsCoarseSame(1.0, 1.0 + 1.1e-6))
    pass("coarse same 1e-6");
  else fail("coarse same 1e-6", "tolerance");
  if (!gpsCoarseSame(NAN, 1.0)) pass("coarse same rejects nan");
  else fail("coarse same rejects nan", "true");

  auto axisOk = [](double lat, double lon, double clat, double clon, uint32_t grid, const char* name) {
    double dlat = std::fabs(clat - lat) * 111320.0;
    double dlon = clon - lon;
    while (dlon > 180.0) dlon -= 360.0;
    while (dlon < -180.0) dlon += 360.0;
    double c = std::cos(clat * 3.14159265358979323846 / 180.0);
    if (c < 0.01) c = 0.01;
    double mlon = std::fabs(dlon) * 111320.0 * c;
    double lim = (double)grid / 2.0 + 2.0;
    if (dlat <= lim && mlon <= lim) return true;
    char b[120];
    std::snprintf(b, sizeof(b), "%s dlat=%.2f mlon=%.2f lim=%.1f", name, dlat, mlon, lim);
    fail(name, b);
    return false;
  };

  {
    double a1, o1, a2, o2;
    if (!gpsCoarseSnap(37.7749, -122.4194, 1000, &a1, &o1) ||
        !gpsCoarseSnap(37.7749, -122.4194, 1000, &a2, &o2))
      fail("coarse determinism", "false");
    else if (a1 != a2 || o1 != o2) fail("coarse determinism", "mismatch");
    else pass("coarse determinism");
    if (std::fabs(a1 - 37.7749) > 1e-6 || std::fabs(o1 - (-122.4194)) > 1e-6)
      pass("coarse differs from generic input");
    else fail("coarse differs from generic input", "equal");
    axisOk(37.7749, -122.4194, a1, o1, 1000, "generic within grid/2");
  }

  {
    const uint32_t grid = 1000;
    const double latStep = (double)grid / 111320.0;
    double clat, clon;
    gpsCoarseSnap(48.2, 11.5, grid, &clat, &clon);
    double c = std::cos(clat * 3.14159265358979323846 / 180.0);
    if (c < 0.01) c = 0.01;
    double lonStep = latStep / c;
    bool same = true;
    const double frac[] = {0.0, 0.2, -0.2, 0.4, -0.4};
    for (double fy : frac) {
      for (double fx : frac) {
        double lat = clat + fy * latStep;
        double lon = clon + fx * lonStep;
        double a, o;
        if (!gpsCoarseSnap(lat, lon, grid, &a, &o) || a != clat || o != clon) same = false;
        axisOk(lat, lon, a, o, grid, "cell point within grid/2");
      }
    }
    if (same) pass("coarse one cell identical");
    else fail("coarse one cell identical", "drift");

    double nlat, nlon;
    double nextLat = clat + latStep;
    gpsCoarseSnap(nextLat, clon, grid, &nlat, &nlon);
    if (near(nlat - clat, latStep, 1e-9)) pass("coarse neighbour lat one step");
    else {
      char b[80];
      std::snprintf(b, sizeof(b), "dlat=%.12f step=%.12f", nlat - clat, latStep);
      fail("coarse neighbour lat one step", b);
    }
    gpsCoarseSnap(clat, clon + lonStep, grid, &nlat, &nlon);
    if (nlat == clat && near(nlon - clon, lonStep, 1e-9)) pass("coarse neighbour lon one step");
    else {
      char b[96];
      std::snprintf(b, sizeof(b), "dlat=%.9f dlon=%.12f step=%.12f", nlat - clat, nlon - clon, lonStep);
      fail("coarse neighbour lon one step", b);
    }
  }

  {
    double a, o;
    if (!gpsCoarseSnap(-33.8688, -70.6693, 1000, &a, &o)) fail("coarse negative", "false");
    else if (a >= 0 || o >= 0) fail("coarse negative", "sign");
    else if (!axisOk(-33.8688, -70.6693, a, o, 1000, "neg within grid/2")) {
    } else {
      double a2, o2;
      gpsCoarseSnap(-33.8688, -70.6693, 1000, &a2, &o2);
      if (a == a2 && o == o2) pass("coarse negative lat/lon");
      else fail("coarse negative lat/lon", "unstable");
    }
  }

  {
    double eLat, eLon, hLat, hLon;
    gpsCoarseSnap(0.2, 10.0, 1000, &eLat, &eLon);
    gpsCoarseSnap(70.0, 10.0, 1000, &hLat, &hLon);
    double latStep = 1000.0 / 111320.0;
    auto lonStepOf = [&](double snappedLat) {
      double c = std::cos(snappedLat * 3.14159265358979323846 / 180.0);
      if (c < 0.01) c = 0.01;
      return latStep / c;
    };
    double s0 = lonStepOf(eLat);
    double s70 = lonStepOf(hLat);
    if (s70 > s0 * 2.0) pass("coarse high lat lon step grows");
    else {
      char b[80];
      std::snprintf(b, sizeof(b), "s0=%.6f s70=%.6f", s0, s70);
      fail("coarse high lat lon step grows", b);
    }
    double a80, o80, a80b, o80b;
    gpsCoarseSnap(80.0, 15.0, 5000, &a80, &o80);
    double step80 = lonStepOf(a80) * 5.0;  // grid 5000 is 5x the 1000 m step
    (void)step80;
    gpsCoarseSnap(80.0, o80 + (latStep * 5.0) / std::max(std::cos(a80 * 3.14159265358979323846 / 180.0), 0.01),
                  5000, &a80b, &o80b);
    if (a80b == a80 && o80b != o80) pass("coarse lat 80 lon neighbour");
    else fail("coarse lat 80 lon neighbour", "stuck");
    bool finite = true;
    const double lats[] = {60.0, 70.0, 75.0, 80.0};
    for (double lat : lats) {
      double a, o;
      if (!gpsCoarseSnap(lat, 25.0, 1000, &a, &o) || !std::isfinite(a) || !std::isfinite(o)) finite = false;
      if (a < 59.0 || a > 81.0) finite = false;
    }
    if (finite) pass("coarse lat 60-80 finite");
    else fail("coarse lat 60-80 finite", "range");
  }

  {
    bool ok = true;
    const double lats[] = {90.0, -90.0, 89.9, -89.9, 0.0};
    const double lons[] = {0.0, 180.0, -180.0, 179.9, -179.9, 45.0};
    for (double lat : lats) {
      for (double lon : lons) {
        double a, o;
        if (!gpsCoarseSnap(lat, lon, 1000, &a, &o) || !std::isfinite(a) || !std::isfinite(o)) ok = false;
        if (a < -90.0 || a > 90.0 || o < -180.0 || o > 180.0) ok = false;
        double a2, o2;
        gpsCoarseSnap(lat, lon, 50000, &a2, &o2);
        if (!std::isfinite(a2) || !std::isfinite(o2) || a2 < -90.0 || a2 > 90.0 || o2 < -180.0 || o2 > 180.0)
          ok = false;
      }
    }
    double a, o;
    if (!gpsCoarseSnap(1000.0, 1000.0, 1000, &a, &o)) ok = false;
    if (a < -90.0 || a > 90.0 || o < -180.0 || o > 180.0) ok = false;
    if (!gpsCoarseSnap(0.0, 0.0, 0, &a, &o)) ok = false;
    if (ok) pass("coarse poles and antimeridian");
    else fail("coarse poles and antimeridian", "blew up");
  }

  {
    auto check = [](bool remote, bool worker, bool admin, bool want, const char* name) {
      bool got = gpsExactAllowed(remote, worker, admin);
      if (got == want) pass(name);
      else fail(name, want ? "expected true" : "expected false");
    };
    check(false, false, false, true, "exact local");
    check(false, true, false, true, "exact local+worker");
    check(false, false, true, true, "exact local+admin");
    check(true, true, false, true, "exact worker");
    check(true, false, true, true, "exact admin");
    check(true, true, true, true, "exact worker+admin");
    check(true, false, false, false, "exact remote non-admin");
  }

  {
    // Exact BG77 reply shape from the bench (2D fix), coordinates replaced.
    GpsFix f;
    bool ok = gpsParseQgpsloc("AT+QGPSLOC=2\r\n+QGPSLOC: 233519.000,40.12345,-75.54321,1.3,352.5,2,0.00,0.0,0.0,141226,06\r\n\r\nOK\r\n", &f);
    expect("bench 2d parse", ok && f.nfields == 11 && f.fix == 2 && f.sats == 6);
    expect("bench 2d values", f.lat > 40.123 && f.lat < 40.124 && f.lon < -75.543 && f.lon > -75.544 &&
                                  f.hdop > 1.29f && f.hdop < 1.31f);
    expect("bench 2d quality", gpsFixQualityOk(f.hdop, f.sats));
    expect("bench 2d utc/date", strcmp(f.utc, "233519.000") == 0 && strcmp(f.date, "141226") == 0);
    GpsFix g;
    expect("10 fields no sats", gpsParseQgpsloc("+QGPSLOC: 1.0,1.5,2.5,0.9,1,3,0,0,0,010126\r\nOK", &g) &&
                                    g.nfields == 10 && g.sats == 0);
    expect("bad lat stops", gpsParseQgpsloc("+QGPSLOC: 1.0,abc,2.5,0.9,1,3", &g) == false);
    expect("cme no parse", gpsParseQgpsloc("+CME ERROR: 516", &g) == false);
  }
  if (gFail) {
    std::printf("FAIL test-gpsloc\n");
    return 1;
  }
  std::printf("PASS test-gpsloc\n");
  return 0;
}
