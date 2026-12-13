#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(LTE_CHECKIN) && LTE_CHECKIN

class Adafruit_LittleFS;
namespace mesh { class MainBoard; }

void lteCheckinBegin(Adafruit_LittleFS* fs, const char* meshVersion);
void lteCheckinLoop(mesh::MainBoard& board);
// True while a modem session must not sleep (PWRKEY pulse, AT, HTTP, SMS exchange).
// False in periodic idle and in SMS eDRX listen, where RI or UART RX wakes the core.
bool lteCheckinActive();
// Returns true when the line was an LTE CLI command (handled or rejected).
// remote: mesh admin or a dashboard "cli" job. USB serial passes false.
bool lteCheckinHandleCli(char* command, char* reply, bool remote);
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
// Solar charge status (MPPT controller LEDs). False when lte.solar is off.
// Samples now (about 1 ms). state: 0 idle, 1 charging, 2 full, 3 both.
// charging = red LED lit, full = green LED lit (always false when !greenWired).
bool lteSolarRead(uint8_t* state, bool* charging, bool* full, bool* greenWired);
// Blocking modem power-off for SYSTEMOFF. Bounded. Already-off is a no-pulse.
void lteCheckinShutdownModem();

#endif
