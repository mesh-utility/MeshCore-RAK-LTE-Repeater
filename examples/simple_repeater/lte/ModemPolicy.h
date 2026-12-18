#pragma once

// Beta.1 modem power policy. Pure C++11. No Arduino. Host-tested.
//
// FORK_POWER_SAVING=0: stock MeshCore powersaving pref stays at its struct
// default (off). The fork does not default it on and does not duty-cycle RX.
// FORK_POWER_SAVING=1 compiles the old default-on pref. It does not power the
// modem off. Stay-off was removed for both values.
//
// FORK_MODEM_LIGHT_SLEEP=0: do not send AT+QSCLK. The modem stays in idle
// (about 20 mA) at CFUN=1. Flag 1 may send AT+QSCLK=1; beta.1 leaves it at 0.
//
// After a session, abort, idle timeout, GPS end, or OTA end the next action
// is stay on. A dead AT answer is one recover (CFUN=1,1 or a PWRKEY off-then-on
// that always ends with power-on), then a 60 s retry. Low battery does not
// block a session. lte.mode off stops the check-in timer only.

#ifndef FORK_POWER_SAVING
#define FORK_POWER_SAVING 0
#endif
#ifndef FORK_MODEM_LIGHT_SLEEP
#define FORK_MODEM_LIGHT_SLEEP 0
#endif

#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

enum ModemNext : uint8_t {
  MODEM_NEXT_STAY = 0,
  MODEM_NEXT_RECOVER = 1
};

// CPIN kinds. Same numbers as SimCpinKind.
enum ModemCpin : uint8_t {
  MODEM_CPIN_NONE = 0,
  MODEM_CPIN_READY = 1,
  MODEM_CPIN_PIN = 2,
  MODEM_CPIN_PUK = 3,
  MODEM_CPIN_MISSING = 4,
  MODEM_CPIN_RETRY = 5,
  MODEM_CPIN_ERROR = 6
};

// Channel 111. 0 stays "Off" so an old profile label still matches that code.
// 1 and 2 were "On (idle)" and "Running" and are not emitted. New states are
// 3..6 so those old words are not reused.
enum ModemReport : uint8_t {
  MODEM_REPORT_OFF = 0,
  MODEM_REPORT_REGISTERED = 3,
  MODEM_REPORT_SEARCHING = 4,
  MODEM_REPORT_NOSIM = 5,
  MODEM_REPORT_ERROR = 6
};

enum : uint32_t {
  MODEM_POWER_RETRY_MS = 60000u,
  LTE_BACKOFF_START_MS = 300000u,
  LTE_BACKOFF_CAP_SEC = 3600u,
  LTE_ENROLL_FAIL_MIN_MS = 3600000u
};

// Normal failure ladder: 5 min, then double, capped at min(interval, 3600 s).
// A 24 h heartbeat must not push this wait out to a day. Fast SIM and
// pending-enroll ladders do not use this helper.
inline uint32_t lteNextBackoffMs(uint32_t intervalSec, uint8_t failCount) {
  uint32_t capSec = intervalSec;
  if (capSec > LTE_BACKOFF_CAP_SEC) capSec = LTE_BACKOFF_CAP_SEC;
  if (capSec < 1u) capSec = 1u;
  uint32_t cap = capSec * 1000u;
  uint32_t b = LTE_BACKOFF_START_MS;
  if (b > cap) b = cap;
  for (uint8_t i = 0; i < failCount; i++) {
    if (b >= cap) {
      b = cap;
      break;
    }
    uint32_t n = b * 2u;
    b = (n < b || n > cap) ? cap : n;
  }
  return b;
}

// A 404 or a bad enroll body waits at least an hour. The interval part is
// capped at 3600 s so a 24 h heartbeat does not stretch this to a day.
inline uint32_t lteEnrollFailWaitMs(uint32_t intervalSec) {
  uint32_t capSec = intervalSec;
  if (capSec > LTE_BACKOFF_CAP_SEC) capSec = LTE_BACKOFF_CAP_SEC;
  uint32_t wait = capSec * 1000u;
  if (wait < LTE_ENROLL_FAIL_MIN_MS) wait = LTE_ENROLL_FAIL_MIN_MS;
  return wait;
}

inline ModemNext modemNextAfterSession() { return MODEM_NEXT_STAY; }
inline ModemNext modemNextAfterAbort() { return MODEM_NEXT_STAY; }
inline ModemNext modemNextAfterIdle() { return MODEM_NEXT_STAY; }

// alreadyCycled: the PWRKEY off-then-on for this attempt already ran.
// Still dead -> stay in the retry wait (the caller powers on again after 60 s).
// Not yet cycled -> recover now. Never a stay-off.
inline ModemNext modemNextAfterNoAt(int alreadyCycled) {
  return alreadyCycled ? MODEM_NEXT_STAY : MODEM_NEXT_RECOVER;
}

// lte.minv / lte.ota.minv no longer block anything.
inline int lteBatteryBlocksSession(int mv, int minv) {
  (void)mv;
  (void)minv;
  return 0;
}

// lte.mode off stops check-ins. It does not power the modem down.
inline int lteModeOffPowersModem() { return 0; }

// lte off is no longer a command. The dispatcher replies lteCliOffRemovedReply().

// Fresh CEREG this session wins. A power fault with no fresh stat must not
// reuse the last snapshot: that would still say Registered after AT died.
inline int modemReportCereg(int sawReg, int reg, int snapCereg, int fault) {
  if (sawReg) return reg;
  if (fault) return -1;
  return snapCereg;
}

// driverOff: BG77Modem::isOff(). driverReady: isReady().
// fault: last power-on/recover failed and the 60 s retry is pending.
// reportOff: 1 only for a powered-down modem that will not be retried.
// The firmware passes 0. A failed recover is Error, not Off.
inline uint8_t modemReportState(int driverOff, int driverReady, int cpinKind, int cereg, int fault,
                                int reportOff) {
  if (driverOff && reportOff && !fault) return MODEM_REPORT_OFF;
  if (!driverReady) {
    if (driverOff && fault) return MODEM_REPORT_ERROR;
    return MODEM_REPORT_SEARCHING;
  }
  if (cpinKind == MODEM_CPIN_MISSING) return MODEM_REPORT_NOSIM;
  if (cpinKind == MODEM_CPIN_PIN || cpinKind == MODEM_CPIN_PUK || cpinKind == MODEM_CPIN_ERROR)
    return MODEM_REPORT_ERROR;
  if (cereg == 3) return MODEM_REPORT_ERROR;
  if ((cereg == 1 || cereg == 5) &&
      (cpinKind == MODEM_CPIN_READY || cpinKind == MODEM_CPIN_NONE || cpinKind == MODEM_CPIN_RETRY))
    return MODEM_REPORT_REGISTERED;
  if (fault && cereg != 1 && cereg != 5) return MODEM_REPORT_ERROR;
  return MODEM_REPORT_SEARCHING;
}

inline const char* modemReportWord(uint8_t code) {
  switch (code) {
    case MODEM_REPORT_OFF: return "Off";
    case MODEM_REPORT_REGISTERED: return "Registered";
    case MODEM_REPORT_SEARCHING: return "Searching";
    case MODEM_REPORT_NOSIM: return "No SIM";
    case MODEM_REPORT_ERROR: return "Error";
    default: return "Error";
  }
}

inline const char* ltePowerLine() {
#if FORK_POWER_SAVING
  return "power: fork power saving";
#else
  return "power: stock (modem always on)";
#endif
}

// nullptr: do not send the command at all.
inline const char* modemLightSleepAt() {
#if FORK_MODEM_LIGHT_SLEEP
  return "AT+QSCLK=1";
#else
  return nullptr;
#endif
}

// Append the power phrase when it fits. cap includes the NUL. Returns length.
inline int lteStatusAddPower(char* dst, size_t cap) {
  if (!dst || cap < 2) return -1;
  const char* p = ltePowerLine();
  size_t n = strlen(dst);
  size_t pn = strlen(p);
  if (n + 1 + pn >= cap) return (int)n;
  dst[n] = ' ';
  memcpy(dst + n + 1, p, pn + 1);
  return (int)(n + 1 + pn);
}

// CEREG poll verdict for a check-in session. 1/5 registered. 0, 2 and 3 keep
// waiting: 3 (denied) is often a transient visited-PLMN reject on a roaming SIM
// while the modem hunts, e.g. right after a GNSS run. Only the deadline fails.
enum { LTE_REG_WAIT = 0, LTE_REG_OK = 1, LTE_REG_FAIL_DENIED = 2, LTE_REG_FAIL_NONE = 3 };
inline int lteRegPollVerdict(int reg, uint32_t elapsedMs, uint32_t deadlineMs) {
  if (reg == 1 || reg == 5) return LTE_REG_OK;
  if (elapsedMs > deadlineMs) return reg == 3 ? LTE_REG_FAIL_DENIED : LTE_REG_FAIL_NONE;
  return LTE_REG_WAIT;
}

// Boot GPS waits for the boot/enroll check-in. After a failure the check-in is
// retried on the backoff; boot GPS runs after a success or after 3 failures.
inline bool lteBootGpsAfterCheckin(bool ok, unsigned fails) { return ok || fails >= 3; }

// A user check-in (USB, mesh, portal push) stops an automatic GPS search.
// A user-started 'lte gps' run is not stopped.
inline bool lteCheckinStopsGps(bool gpsRunning, bool gpsAuto) { return gpsRunning && gpsAuto; }

// "status post failed http404". cause may be empty. Returns the length.
inline int lteHttpFailText(char* dst, size_t cap, const char* what, const char* cause) {
  if (!dst || cap == 0) return -1;
  int n = (cause && cause[0]) ? snprintf(dst, cap, "%s %s", what, cause) : snprintf(dst, cap, "%s", what);
  return n;
}

// +CGCONTRDP: <cid>,<bearer>,"<apn>",<local>,<gw>,<dns1>,<dns2>. Copies the two DNS
// servers (dotted IPv4, not 0.0.0.0) into d1/d2. Returns how many were found (0-2).
inline int lteParseContRdpDns(const char* resp, char* d1, size_t c1, char* d2, size_t c2) {
  if (d1 && c1) d1[0] = 0;
  if (d2 && c2) d2[0] = 0;
  if (!resp || !d1 || !d2 || c1 < 8 || c2 < 8) return 0;
  const char* p = strstr(resp, "+CGCONTRDP:");
  if (!p) return 0;
  p += 11;
  int field = 0, found = 0;
  char tok[24];
  size_t n = 0;
  bool inq = false;
  for (;; p++) {
    char c = *p;
    bool end = (c == 0 || c == '\r' || c == '\n');
    if (c == '"') { inq = !inq; continue; }
    if (!end && (c != ',' || inq)) {
      if (n + 1 < sizeof(tok)) tok[n++] = c;
      continue;
    }
    tok[n] = 0;
    if (field == 5 || field == 6) {
      bool ok = n >= 7 && n < 16 && strcmp(tok, "0.0.0.0") != 0;
      int dots = 0;
      for (size_t i = 0; ok && i < n; i++) {
        if (tok[i] == '.') dots++;
        else if (tok[i] < '0' || tok[i] > '9') ok = false;
      }
      if (ok && dots == 3) {
        if (field == 5) snprintf(d1, c1, "%s", tok);
        else snprintf(d2, c2, "%s", tok);
        found++;
      }
    }
    n = 0;
    field++;
    if (end || field > 6) break;
  }
  return found;
}

// "+QCFG: \"<key>\",<value>" from a QCFG query. True when value equals want. Trailing "00"
// pairs are ignored (a 3-RAT reply 020300 is the same order as 0203). For a RAT list
// (nwscanseq, two digits per RAT) the modem fills in the RATs the write left out: the BG77
// answers 020301 after a write of 0203 (01 = GSM, which it does not even have). So a reply that
// starts with the wanted order and only adds RATs the wanted order does not name is the same.
// Anything else (ERROR, missing line, another order) is false, and the caller writes the setting.
// Seq 3946 trace: comparing 020301 with 0203 as plain text failed every time, so every check-in
// wrote nwscanseq with <effect>=1. About 15 s later the BG77 lost registration (CEREG 2, then 3,
// then a pdpdeact) for 40-60 s, and the first DNS lookup went unanswered.
// Why: writing nwscanseq or iotopmode with <effect>=1 applies it at once, which makes the
// BG77 search the network again. On the Hologram SIM that moved the repeater to another
// carrier at the start of every check-in and OTA job, and the first DNS lookups on the
// fresh bearer went unanswered. The values are saved by the modem, so write only on a change.
inline bool lteQcfgIs(const char* resp, const char* key, const char* want) {
  if (!resp || !key || !want) return false;
  char pat[32];
  int pn = snprintf(pat, sizeof(pat), "+QCFG: \"%s\",", key);
  if (pn <= 0 || (size_t)pn >= sizeof(pat)) return false;
  const char* p = strstr(resp, pat);
  if (!p) return false;
  p += pn;
  while (*p == ' ' || *p == '"') p++;
  char v[16];
  size_t n = 0;
  while (*p && *p != '\r' && *p != '\n' && *p != ',' && *p != '"' && *p != ' ' && n + 1 < sizeof(v)) v[n++] = *p++;
  v[n] = 0;
  char w[16];
  size_t wn = strlen(want);
  if (n == 0 || wn == 0 || wn >= sizeof(w)) return false;
  memcpy(w, want, wn + 1);
  while (n > 2 && (n % 2) == 0 && v[n - 1] == '0' && v[n - 2] == '0') v[n -= 2] = 0;
  while (wn > 2 && (wn % 2) == 0 && w[wn - 1] == '0' && w[wn - 2] == '0') w[wn -= 2] = 0;
  if (strcmp(v, w) == 0) return true;
  // RAT list: the wanted order, then only RATs it does not name (whole two-digit groups).
  if ((wn % 2) != 0 || n <= wn || ((n - wn) % 2) != 0 || strncmp(v, w, wn) != 0) return false;
  for (size_t i = wn; i < n; i += 2) {
    if (v[i] < '0' || v[i] > '9' || v[i + 1] < '0' || v[i + 1] > '9') return false;
    if (v[i] == '0' && v[i + 1] == '0') return false;
    for (size_t k = 0; k < wn; k += 2)
      if (w[k] == v[i] && w[k + 1] == v[i + 1]) return false;
  }
  return true;
}

// Check-in HTTP job phases: 0 deferred acks, 1 status, 2 commands, 3 acks,
// 4 done, 5 enroll. Enroll runs first and is not terminal: a good reply moves
// to phase 0 in the same session. Only phase 4 ends the job.
enum { LTE_HTTP_DEFERRED = 0, LTE_HTTP_STATUS = 1, LTE_HTTP_GET = 2, LTE_HTTP_ACKS = 3,
       LTE_HTTP_DONE = 4, LTE_HTTP_ENROLL = 5 };
inline int lteHttpFirstPhase(int enroll) { return enroll ? LTE_HTTP_ENROLL : LTE_HTTP_DEFERRED; }
inline int lteHttpPhaseDone(int phase) { return phase == LTE_HTTP_DONE; }
inline int lteHttpPhaseAfterEnrollOk() { return LTE_HTTP_DEFERRED; }
