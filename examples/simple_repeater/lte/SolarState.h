#pragma once

#include <stdint.h>

// Pure solar charge-status helpers. C++11, no Arduino.
// Host-tested by tools/rak-lte/test_solar.cpp.
//
// An external MPPT controller sinks each status LED's cathode (open drain).
// LED on = line pulled LOW. The firmware samples with a brief internal pull-up.

enum SolarState : uint8_t {
  SOLAR_IDLE = 0,      // no LED on: no sun / not charging (or full, when green is not wired)
  SOLAR_CHARGING = 1,  // red on
  SOLAR_FULL = 2,      // green on
  SOLAR_BOTH = 3       // both on at once (unusual; maybe blinking)
};

// redOn / greenOn: LED lit (pin read LOW). greenWired false => greenOn ignored.
SolarState solarDecode(bool redOn, bool greenOn, bool greenWired);
// "charging" | "full" | "idle" | "both"
const char* solarStateWord(SolarState s);
// "on" | "off"
const char* solarLedWord(bool on);

// Two matching consecutive samples are required before the stable state changes.
struct SolarDebounce {
  SolarState last;
  SolarState stable;
  bool haveLast;
  bool haveStable;
};
void solarDebounceReset(SolarDebounce* d);
// Returns true when the stable state changed (including the first stable state).
bool solarDebounceFeed(SolarDebounce* d, SolarState s);
