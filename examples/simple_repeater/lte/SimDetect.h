#pragma once

// SIM bring-up decisions. No Arduino types. Host tests compile this with SimDetect.cpp.
//
// AT text matches BG95&BG77&BG600L AT Commands Manual:
//   AT+CPIN?            -> +CPIN: <code>     (READY, SIM PIN, SIM PUK, ...)
//   CME 10              (U)SIM not inserted  (verbose: "SIM not inserted")
//   CME 13 / 14         (U)SIM failure / busy
//   AT+QSIMSTAT?        -> +QSIMSTAT: <enable>,<inserted_status>
//   AT+QSIMDET?         -> +QSIMDET: <enable>,<insert_level>
//   AT+QCCID            -> +QCCID: <ICCID>
// AT+QSIMDET takes effect after a modem reboot (manual: "takes effect after rebooting").
// AT+CFUN=1,1 is that reboot: <rst>=1 is valid only with <fun>=1.

#include <stddef.h>
#include <stdint.h>

enum SimCpinKind : uint8_t {
  SIM_CPIN_NONE = 0,
  SIM_CPIN_READY,
  SIM_CPIN_PIN,     // SIM PIN / PIN2 / other PIN. Do not send a PIN.
  SIM_CPIN_PUK,
  SIM_CPIN_MISSING, // CME 10 or "not inserted"
  SIM_CPIN_RETRY,   // CME 13, 14, NOT READY, or no code yet
  SIM_CPIN_ERROR
};

struct SimCpinParse {
  SimCpinKind kind;
  int cme; // -1 when the reply has no +CME ERROR code
};

// Poll gap and total budget after AT+CFUN=1. The first CPIN is immediate;
// a retryable reply waits one gap, until the budget is used up.
enum : uint32_t {
  SIM_CPIN_GAP_MS = 1500,
  SIM_CPIN_BUDGET_MS = 20000,
  SIM_FAST_HOUR_MS = 3600000u
};

enum SimDetMode : uint8_t { SIMDET_AUTO = 0, SIMDET_ON = 1, SIMDET_OFF = 2 };

SimCpinParse simParseCpin(const char* text);

// True while this reply should be asked again and elapsed is still inside the budget.
bool simCpinAgain(SimCpinKind kind, uint32_t elapsedMs);

// +QSIMSTAT: <enable>,<inserted_status>  enable 0/1, inserted 0 removed, 1 inserted, 2 unknown.
bool simParseQsimstat(const char* text, int* enable, int* inserted);

// +QSIMDET: <enable>,<insert_level>
bool simParseQsimdet(const char* text, int* enable, int* level);

// Last 4 digits of an AT+QCCID reply. A single trailing F is dropped. False if no ICCID.
bool simIccidLast4(const char* text, char out[5]);

bool simDetParse(const char* text, SimDetMode* mode);
const char* simDetName(SimDetMode mode);

// Once per boot. auto: only when CPIN says missing and hot-plug detect is enabled.
// off: when detect is enabled, before trusting CPIN. on: never.
// detEnable -1 means the query failed; do not write QSIMDET in that case.
bool simShouldClearDet(SimDetMode mode, SimCpinKind kind, int detEnable, int alreadyTried);

// Fast ladder while the failure is sim missing / sim not ready / sim pin /
// sim puk / sim failure, for the first hour after boot or an lte.* settings
// change. Otherwise normalMs (the interval ladder). fails is the count before
// it is incremented: 30 s, 60 s, 2 min, then every 5 min.
uint32_t simFastDelayMs(unsigned fails);
uint32_t simRetryDelayMs(int reasonFast, uint32_t ageMs, unsigned fails, uint32_t normalMs);
int simReasonIsFast(const char* why);

// "sim pin" / "sim puk" / "sim missing" / "sim not ready".
const char* simFailReason(SimCpinKind kind);

// +QINISTAT: <status>   0 initial, 1 CPIN READY, 2 SMS init done, 3 = 1+2.
bool simParseQinistat(const char* text, int* status);

// Serial line for a finished "not inserted" result. Includes the reseat hint.
// Returns length, or -1 if it does not fit.
int simMissingUserLine(int cme, char* dst, size_t cap);

// 1 = leave the modem powered between fast SIM retries while ageMs is inside
// the first hour. This build returns 0: see SimDetect.cpp.
int simHoldPower(int reasonFast, uint32_t ageMs);

struct SimSnap {
  char state[16]; // ready | not inserted | pin | puk | error | unknown
  int cme;
  char iccid4[5];
  int cereg;
  int csq;
  int rsrp;
  int rsrq;
  int haveRf;
  char op[24];
  int statEn;
  int statIns;
  int detEn;
  int detLvl;
  int qini; // AT+QINISTAT, -1 if not read
};

void simSnapInit(SimSnap* s);
void simSnapSetCpin(SimSnap* s, const SimCpinParse* p);

// Short word for the one-line lte status reply: rdy|miss|pin|puk|err|unk
const char* simSnapShort(const SimSnap* s);

// Three lines, each under 160 chars, separated by '\n'. No trailing newline.
// Returns length, or -1 if it does not fit.
int simFormatLines(const SimSnap* s, char* dst, size_t cap);

// Status JSON "msg" value (no quotes). Kept to 179 chars so the portal's 180 cap holds it.
int simFormatMsg(char* dst, size_t cap, const char* meshVer, const char* result, const SimSnap* s);

// CME 13 (SIM failure) and CME 14 (SIM busy) are retried on SIM-touching commands.
int simCmeRetryable(int cme);

// 1 = try again. failsSoFar is completed failures (0 on the first failure).
// Three retries after the first try (four tries). The caller waits SIM_CPIN_GAP_MS.
int simCmdRetry(int cme, int failsSoFar);

// AT+QINISTAT is a sum. Bit 0 (status & 1) means CPIN READY. 1 and 3 are ready.
int simQiniCpinReady(int status);

enum SimGateAct : uint8_t {
  SIM_GATE_WAIT = 0,
  SIM_GATE_READY = 1,
  SIM_GATE_PIN = 2,
  SIM_GATE_PUK = 3,
  SIM_GATE_MISSING = 4,
  SIM_GATE_NOT_READY = 5
};

// After power-up, before the first SIM command. PIN/PUK win over QINISTAT bit 0.
// qini is -1 when AT+QINISTAT has not been read this pass.
// CME 10/13/14, NOT READY, NOT INSERTED, and an empty reply wait until the budget.
SimGateAct simGateAct(const SimCpinParse* cpin, int qini, uint32_t elapsedMs);

// "iccid: cme 13". QCCID stays optional; the cached ICCID is not cleared.
int simIccidFailNote(int cme, char* dst, size_t cap);

// Flap tracker. Times are injected so host tests do not read a clock.
// failCount counts CME 13/14 episodes this boot (a retry burst is one episode).
struct SimTrack {
  char state[16];
  int cme;
  uint32_t lastReadyMs;
  uint32_t lastCmeMs;
  uint16_t failCount;
  char iccid[24];
  uint32_t iccidMs;
  uint8_t flap;
  uint8_t failOpen;
};

void simTrackInit(SimTrack* t);
void simTrackOnCpin(SimTrack* t, const SimCpinParse* p, uint32_t nowMs);
void simTrackNoteCme(SimTrack* t, int cme, uint32_t nowMs);
void simTrackOnIccid(SimTrack* t, const char* iccid, uint32_t nowMs);

// "SIM unstable: ready 6 min ago, then CME 13". 0 when it is not flapping.
int simTrackFlapLine(const SimTrack* t, uint32_t nowMs, char* dst, size_t cap);
const char* simTrackHint();

// " ago=6m sf=2" plus " flap=13" when flapping. -1 if it does not fit.
int simStatusSuffix(const SimTrack* t, uint32_t nowMs, char* dst, size_t cap);

// base plus the suffix when the whole line fits in cap (no partial suffix).
int simStatusJoin(const char* base, const SimTrack* t, uint32_t nowMs, char* dst, size_t cap);

// simFormatMsg plus the short suffix, still capped at 179.
int simFormatMsgTrack(char* dst, size_t cap, const char* meshVer, const char* result, const SimSnap* s,
                      const SimTrack* t, uint32_t nowMs);

// 0 wait, 1 modem is back, 2 start one PWRKEY cycle, 3 give up.
// 30 s. 29999 still waits. alreadyCycled means the PWRKEY cycle already ran.
int modemResetDecide(int sawRdy, int atOk, uint32_t elapsedMs, int alreadyCycled);

enum : uint32_t { MODEM_RESET_WAIT_MS = 30000u, MODEM_MIN_OFF_MS = 3000u };

// Milliseconds to wait before the next PWRKEY high. offStamp 0 means this boot
// has not powered the modem off (no wait). Otherwise at least MODEM_MIN_OFF_MS
// after POWERED DOWN or the end of the off pulse.
uint32_t modemOffWaitMs(uint32_t offStamp, uint32_t nowMs);

// Fits in the 96-byte lte-last head.
int lteIdleOffLine(uint32_t sec, char* dst, size_t cap);
