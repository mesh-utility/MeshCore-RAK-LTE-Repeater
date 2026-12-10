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
bool lteOtaHandleCli(char* command, char* reply, bool remote);
void lteOtaRequestAbort();
void lteOtaApplyDefaults();
bool lteOtaLoadKey(const char* key, const char* val);
void lteOtaCfgAppend(char* buf, size_t cap);

#endif
