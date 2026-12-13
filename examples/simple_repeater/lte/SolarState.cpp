#include "SolarState.h"

#include <stddef.h>

SolarState solarDecode(bool redOn, bool greenOn, bool greenWired) {
  if (!greenWired) greenOn = false;
  if (redOn && greenOn) return SOLAR_BOTH;
  if (redOn) return SOLAR_CHARGING;
  if (greenOn) return SOLAR_FULL;
  return SOLAR_IDLE;
}

const char* solarStateWord(SolarState s) {
  switch (s) {
    case SOLAR_CHARGING: return "charging";
    case SOLAR_FULL: return "full";
    case SOLAR_BOTH: return "both";
    case SOLAR_IDLE:
    default: return "idle";
  }
}

const char* solarLedWord(bool on) { return on ? "on" : "off"; }

void solarDebounceReset(SolarDebounce* d) {
  if (!d) return;
  d->last = SOLAR_IDLE;
  d->stable = SOLAR_IDLE;
  d->haveLast = false;
  d->haveStable = false;
}

bool solarDebounceFeed(SolarDebounce* d, SolarState s) {
  if (!d) return false;
  bool changed = false;
  if (d->haveLast && d->last == s) {
    if (!d->haveStable || d->stable != s) {
      d->stable = s;
      d->haveStable = true;
      changed = true;
    }
  }
  d->last = s;
  d->haveLast = true;
  return changed;
}
