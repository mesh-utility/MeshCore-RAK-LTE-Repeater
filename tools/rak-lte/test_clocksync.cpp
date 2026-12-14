// Host tests for ClockSync (lte.clock.auto). g++ -std=c++17.
#include "ClockSync.h"
#include <stdio.h>

static int fails = 0, passes = 0;
#define CHECK(c) do { if (c) passes++; else { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

int main() {
  // csEpoch reference values
  CHECK(csEpoch(2025, 1, 1, 0, 0, 0) == 1735689600UL);
  CHECK(csEpoch(2026, 12, 13, 23, 59, 30) == 1797206370UL);
  CHECK(csEpoch(2028, 2, 29, 12, 0, 0) == 1835438400UL);
  CHECK(csEpoch(2027, 2, 29, 0, 0, 0) == 0);      // not leap
  CHECK(csEpoch(2026, 13, 1, 0, 0, 0) == 0);
  CHECK(csEpoch(2026, 4, 31, 0, 0, 0) == 0);
  CHECK(csEpoch(2026, 1, 1, 24, 0, 0) == 0);
  CHECK(csEpoch(1999, 1, 1, 0, 0, 0) == 0);

  uint32_t e = 1;
  // GPS: ddmmyy + hhmmss.sss
  CHECK(csParseGps("235930.000", "131226", &e) && e == 1797206370UL);
  CHECK(csParseGps("235930", "131226", &e) && e == 1797206370UL);   // no fraction
  CHECK(csParseGps("120000.0", "290228", &e) && e == 1835438400UL); // 2-digit year 28 -> 2028, leap day
  CHECK(csParseGps("000000.000", "010125", &e) && e == 1735689600UL);
  CHECK(csParseGps("000000.000", "311279", &e) && e == csEpoch(2079, 12, 31, 0, 0, 0)); // yy=79 -> 2079
  CHECK(!csParseGps("000000.000", "060180", &e) && e == 0);   // yy=80 -> 1980, rejected
  // bad fields
  CHECK(!csParseGps("", "131226", &e) && e == 0);
  CHECK(!csParseGps("23593", "131226", &e));
  CHECK(!csParseGps("2359a0.000", "131226", &e));
  CHECK(!csParseGps("235930.0x0", "131226", &e));
  CHECK(!csParseGps("246000.000", "131226", &e));
  CHECK(!csParseGps("235960.000x", "131226", &e));
  CHECK(!csParseGps("235930.000", "13122", &e));
  CHECK(!csParseGps("235930.000", "1312260", &e));
  CHECK(!csParseGps("235930.000", "321226", &e));
  CHECK(!csParseGps("235930.000", "131326", &e));
  CHECK(!csParseGps("235930.000", "290227", &e));   // 2027 not leap
  CHECK(!csParseGps("235930.000", "00122a", &e));
  CHECK(!csParseGps(nullptr, "131226", &e));
  CHECK(!csParseGps("235930.000", nullptr, &e));

  // network time
  CHECK(csParseNet("+QLTS: \"2026/12/13,23:59:30+00,0\"\r\nOK", &e) && e == 1797206370UL);
  // local 18:59:30 at -20 quarter hours (UTC-5) = 23:59:30Z
  CHECK(csParseNet("+QLTS: \"2026/12/13,18:59:30-20,0\"", &e) && e == 1797206370UL);
  CHECK(csParseNet("+CCLK: \"26/12/13,18:59:30-20\"\r\n\r\nOK", &e) && e == 1797206370UL);
  // +04 = UTC+1 crossing midnight
  CHECK(csParseNet("+CCLK: \"26/12/14,00:59:30+04\"", &e) && e == 1797206370UL);
  CHECK(csParseNet("+CCLK: \"26/12/13,23:59:30\"", &e) && e == 1797206370UL);   // no zone
  CHECK(!csParseNet("+CCLK: \"80/01/06,00:00:20+00\"", &e));   // BG77 default with no NITZ = 1980
  CHECK(!csParseNet("+QLTS: \"1980/01/06,00:00:20+00,0\"", &e));
  CHECK(csParseNet("+QLTS: \"2024/05/15,20:50:00+00,0\"", &e) && !csClockValid(e));   // parses, but below 2025
  CHECK(!csParseNet("+QLTS: \"\"", &e) && e == 0);
  CHECK(!csParseNet("OK", &e));
  CHECK(!csParseNet("+CCLK: \"26/13/13,18:59:30-20\"", &e));
  CHECK(!csParseNet("+CCLK: \"26/12/13 18:59:30-20\"", &e));
  CHECK(!csParseNet("+CCLK: \"26/12/13,18:5:30-20\"", &e));
  CHECK(!csParseNet("+CCLK: \"26/12/13,18:59:30-99\"", &e));
  CHECK(!csParseNet(nullptr, &e));

  // decisions
  const uint32_t unset = 1715770351UL;   // 2024-05-15, the clkreboot / boot value
  const uint32_t now = 1797206370UL;
  CHECK(csDecide(CS_SRC_GPS, unset, now, true, false, 0) == CS_SET);
  CHECK(csDecide(CS_SRC_NET, unset, now, true, false, 0) == CS_SET);
  CHECK(csDecide(CS_SRC_GPS, unset, now, false, false, 0) == CS_SKIP_OFF);
  CHECK(csDecide(CS_SRC_NET, unset, now, false, false, 0) == CS_SKIP_OFF);
  CHECK(csDecide(CS_SRC_GPS, unset, unset, true, false, 0) == CS_SKIP_BADTIME);   // 2024 candidate
  CHECK(csDecide(CS_SRC_NET, unset, csEpoch(2024, 12, 31, 23, 59, 59), true, false, 0) == CS_SKIP_BADTIME);
  CHECK(csDecide(CS_SRC_GPS, unset, 4102444800UL, true, false, 0) == CS_SKIP_BADTIME);
  CHECK(csDecide(CS_SRC_GPS, unset, 0, true, false, 0) == CS_SKIP_BADTIME);
  // valid clock
  CHECK(csDecide(CS_SRC_GPS, now, now + 60, true, false, 0) == CS_SKIP_CLOSE);
  CHECK(csDecide(CS_SRC_GPS, now, now - 60, true, false, 0) == CS_SKIP_CLOSE);
  CHECK(csDecide(CS_SRC_GPS, now, now + 61, true, false, 0) == CS_SET);
  CHECK(csDecide(CS_SRC_GPS, now, now - 61, true, false, 0) == CS_SET);
  CHECK(csDecide(CS_SRC_NET, now, now + 3600, true, false, 0) == CS_SKIP_VALID);  // GPS wins
  CHECK(csDecide(CS_SRC_GPS, now, now + 3600, true, true, 0) == CS_SKIP_MANUAL);
  CHECK(csDecide(CS_SRC_GPS, now, now + 30, true, true, 0) == CS_SKIP_CLOSE);
  CHECK(csDecide(CS_SRC_GPS, unset, now, true, true, 0) == CS_SET);               // unset beats hand-set
  CHECK(csDecide(CS_SRC_GPS, now, now + 601, true, false, 600) == CS_SKIP_GUARD);
  CHECK(csDecide(CS_SRC_GPS, now, now + 600, true, false, 600) == CS_SET);
  CHECK(csDecide(CS_SRC_GPS, unset, now, true, false, 600) == CS_SET);             // guard only limits a valid clock

  printf("test_clocksync: %d passed, %d failed\n", passes, fails);
  return fails ? 1 : 0;
}
