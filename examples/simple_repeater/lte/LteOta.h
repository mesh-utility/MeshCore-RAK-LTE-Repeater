#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(LTE_OTA) && LTE_OTA

namespace mesh {
class MainBoard;
}

void lteOtaBoot();
void lteOtaNoteBoard(mesh::MainBoard* board);
void lteOtaLoop();
bool lteOtaBusy();
// True when the line is an OTA command (handled here).
// adminAuth is true only for an authenticated mesh admin. USB serial passes
// remote false. A dashboard cli job is remote and not adminAuth.
bool lteOtaHandleCli(char* command, char* reply, bool remote, bool adminAuth = false);

// 0 manual check, 1 manual start, 2 force start, 5 auto.
// 3 and 4 were text-message check/start. They return false and are not
// renumbered, so auto stays 5. Unknown kinds still start a manual check.
// Does not check idle or the battery. False if a job is already running,
// or if kind is 3 or 4.
// The built-in pubkey and the channel manifest URL are used when unset.
bool lteOtaBegin(int kind);
// Portal "lte update check|start" received during a check-in waits here.
// RunDeferred starts it when the check-in is over and the modem is idle.
bool lteOtaDeferredPending();
bool lteOtaRunDeferred();
bool lteOtaAutoEnabled();
uint16_t lteOtaAutoHours();
// True when auto is on and the RAM interval has elapsed. Lost on reboot, so
// the first successful check-in after boot is due. Does not power the modem.
bool lteOtaAutoDue(uint32_t nowMs);
void lteOtaAutoStamp(uint32_t nowMs);
void lteOtaSetAuto(bool on);
bool lteOtaSetAutoHours(unsigned hours);

// "<phase> | <last result>" for the status check-in "ota" field; length 0 at idle/none (OtaReport.h).
size_t lteOtaReportText(char* out, size_t cap);

void lteOtaRequestAbort();
void lteOtaApplyDefaults();
bool lteOtaLoadKey(const char* key, const char* val);
void lteOtaCfgAppend(char* buf, size_t cap);

#endif
