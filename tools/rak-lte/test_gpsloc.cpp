#include "GpsLoc.h"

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

  if (gpsLocSmsMatch("secret", "secret loc")) pass("sms match loc");
  else fail("sms match loc", "false");
  if (gpsLocSmsMatch("secret", "secret GPS")) pass("sms match GPS");
  else fail("sms match GPS", "false");
  if (gpsLocSmsMatch("secret", "secret locate")) pass("sms match locate");
  else fail("sms match locate", "false");
  if (!gpsLocSmsMatch("", " loc")) pass("sms empty pass refused");
  else fail("sms empty pass refused", "true");
  if (!gpsLocSmsMatch("secret", "wrong loc")) pass("sms pass exact");
  else fail("sms pass exact", "matched");
  if (!gpsLocSmsMatch("secret", "secretloc")) pass("sms needs space");
  else fail("sms needs space", "matched");
  if (!gpsLocSmsMatch("secret", "secret reboot")) pass("sms other verb");
  else fail("sms other verb", "matched");

  if (gFail) {
    std::printf("FAIL test-gpsloc\n");
    return 1;
  }
  std::printf("PASS test-gpsloc\n");
  return 0;
}
