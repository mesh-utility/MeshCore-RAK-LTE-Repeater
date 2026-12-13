// Native SolarState checks. g++ -std=c++17 test_solar.cpp SolarState.cpp
#include "SolarState.h"

#include <stdio.h>
#include <string.h>

static int gFail = 0;
static void check(bool ok, const char* what) {
  if (!ok) {
    printf("FAIL %s\n", what);
    gFail++;
  }
}

int main() {
  check(solarDecode(false, false, true) == SOLAR_IDLE, "idle");
  check(solarDecode(true, false, true) == SOLAR_CHARGING, "charging");
  check(solarDecode(false, true, true) == SOLAR_FULL, "full");
  check(solarDecode(true, true, true) == SOLAR_BOTH, "both");
  check(solarDecode(false, true, false) == SOLAR_IDLE, "green unwired ignored");
  check(solarDecode(true, true, false) == SOLAR_CHARGING, "green unwired, red on");
  check(strcmp(solarStateWord(SOLAR_IDLE), "idle") == 0, "word idle");
  check(strcmp(solarStateWord(SOLAR_CHARGING), "charging") == 0, "word charging");
  check(strcmp(solarStateWord(SOLAR_FULL), "full") == 0, "word full");
  check(strcmp(solarStateWord(SOLAR_BOTH), "both") == 0, "word both");
  check(strcmp(solarStateWord((SolarState)9), "idle") == 0, "word out of range");
  check(strcmp(solarLedWord(true), "on") == 0 && strcmp(solarLedWord(false), "off") == 0, "led word");
  check((int)SOLAR_IDLE == 0 && (int)SOLAR_CHARGING == 1 && (int)SOLAR_FULL == 2 && (int)SOLAR_BOTH == 3,
        "telemetry codes");

  SolarDebounce d;
  solarDebounceReset(&d);
  check(!d.haveStable, "reset");
  check(!solarDebounceFeed(&d, SOLAR_CHARGING), "first sample not stable");
  check(solarDebounceFeed(&d, SOLAR_CHARGING), "second match -> stable");
  check(d.haveStable && d.stable == SOLAR_CHARGING, "stable charging");
  check(!solarDebounceFeed(&d, SOLAR_CHARGING), "no change");
  check(!solarDebounceFeed(&d, SOLAR_IDLE), "single blip ignored");
  check(d.stable == SOLAR_CHARGING, "still charging after blip");
  check(!solarDebounceFeed(&d, SOLAR_CHARGING), "back, no change");
  check(!solarDebounceFeed(&d, SOLAR_FULL), "full once");
  check(solarDebounceFeed(&d, SOLAR_FULL), "full twice -> change");
  check(d.stable == SOLAR_FULL, "stable full");
  // alternating (blinking) never settles on a new state
  check(!solarDebounceFeed(&d, SOLAR_IDLE), "alt1");
  check(!solarDebounceFeed(&d, SOLAR_CHARGING), "alt2");
  check(!solarDebounceFeed(&d, SOLAR_IDLE), "alt3");
  check(d.stable == SOLAR_FULL, "alternating keeps last stable");
  check(!solarDebounceFeed(nullptr, SOLAR_IDLE), "null");

  if (gFail) {
    printf("test_solar: %d failure(s)\n", gFail);
    return 1;
  }
  printf("test_solar: all checks passed\n");
  return 0;
}
