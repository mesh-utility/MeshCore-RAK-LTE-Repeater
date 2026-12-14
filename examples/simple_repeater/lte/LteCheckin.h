#pragma once

#include <stddef.h>
#include <stdint.h>

#include "LteTelem.h"

#if defined(LTE_CHECKIN) && LTE_CHECKIN

class Adafruit_LittleFS;
namespace mesh { class MainBoard; }

void lteCheckinBegin(Adafruit_LittleFS* fs, const char* meshVersion);
void lteCheckinLoop(mesh::MainBoard& board);
// True while a modem session must not sleep (PWRKEY pulse, AT, HTTP, OTA).
// False in periodic idle, including a fast-poll hold: the BG77 stays
// registered between polls, but the nRF may light-sleep. The ring pin is
// not armed by this image, so a modem URC during that sleep can be missed.
// The next poll reads CEREG instead of relying on the ring.
bool lteCheckinActive();
// Returns true when the line was an LTE CLI command (handled or rejected).
// remote: mesh path or a dashboard "cli" job. USB serial passes false.
// adminAuth: true only when MyMesh::handleCommand saw sender->isAdmin().
// Never inferred from a null sender or from remote alone.
bool lteCheckinHandleCli(char* command, char* reply, bool remote, bool adminAuth = false);
// "lte", "lte ...", "get lte...", or "set lte...."
bool lteCheckinIsCli(const char* command);
// True while a dashboard cli job is inside the executor (sender is NULL there).
bool lteCheckinWorkerCli();
void lteCheckinSetExecutor(void (*fn)(char* cmd, char* reply));
// Node location without depending on MyMesh. getStored reads prefs lat/lon.
// apply writes prefs+sensors, saves, and flood-adverts. The LTE module only
// passes a coarse cell center here, never an exact GNSS fix.
void lteCheckinSetLocationHooks(bool (*getStored)(double* lat, double* lon),
                               bool (*apply)(double lat, double lon));
// Mesh clock access for lte.clock.auto. handSet: clock set by hand this boot (may be null).
void lteCheckinSetClockHooks(uint32_t (*getNow)(), void (*setNow)(uint32_t epoch), bool (*handSet)());
// Feed a modem reply; +QLTS / +CCLK with a valid time sets an unset clock.
void lteCheckinOfferNetTime(const char* resp);
// Blocking modem power-off for SYSTEMOFF. Bounded. Already-off is a no-pulse.
void lteCheckinShutdownModem();
// Cached LTE/GNSS readings for the admin telemetry block. RAM only.
// Does not power the modem, send AT, sample the battery ADC, or block.
bool lteCheckinTelemSnapshot(LteTelemSnapshot* out);

#endif
