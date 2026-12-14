#include "SimDetect.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char lowerCh(char c) {
  if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
  return c;
}

static bool hasTok(const char* hay, const char* needle) {
  if (!hay || !needle || !needle[0]) return false;
  size_t n = strlen(needle);
  for (const char* p = hay; *p; p++) {
    size_t i = 0;
    for (; i < n; i++) {
      if (lowerCh(p[i]) != lowerCh(needle[i])) break;
    }
    if (i == n) return true;
  }
  return false;
}

static int cmeOf(const char* raw) {
  if (!raw) return -1;
  const char* p = strstr(raw, "+CME ERROR");
  if (!p) return -1;
  const char* c = strchr(p, ':');
  if (!c) return -1;
  c++;
  while (*c == ' ' || *c == '\t') c++;
  if (*c < '0' || *c > '9') return -1;
  return atoi(c);
}

static bool wordAt(const char* p, const char* lit) {
  size_t n = strlen(lit);
  for (size_t i = 0; i < n; i++) {
    if (lowerCh(p[i]) != lowerCh(lit[i])) return false;
  }
  char e = p[n];
  return e == 0 || e == '\r' || e == '\n' || e == ' ' || e == '\t';
}

SimCpinParse simParseCpin(const char* text) {
  SimCpinParse r;
  r.kind = SIM_CPIN_NONE;
  r.cme = cmeOf(text);
  if (!text) {
    r.kind = SIM_CPIN_ERROR;
    return r;
  }
  const char* p = strstr(text, "+CPIN:");
  if (p) {
    p += 6;
    while (*p == ' ' || *p == '\t') p++;
    if (wordAt(p, "READY")) {
      r.kind = SIM_CPIN_READY;
      return r;
    }
    if (hasTok(p, "PUK")) {
      r.kind = SIM_CPIN_PUK;
      return r;
    }
    if (hasTok(p, "PIN")) {
      r.kind = SIM_CPIN_PIN;
      return r;
    }
    if (hasTok(p, "NOT INSERTED") || hasTok(p, "not inserted")) {
      r.kind = SIM_CPIN_MISSING;
      return r;
    }
    if (hasTok(p, "NOT READY")) {
      r.kind = SIM_CPIN_RETRY;
      return r;
    }
  }
  if (r.cme == 10 || hasTok(text, "not inserted")) {
    r.kind = SIM_CPIN_MISSING;
    return r;
  }
  if (r.cme == 13 || r.cme == 14 || hasTok(text, "SIM failure") || hasTok(text, "SIM busy")) {
    r.kind = SIM_CPIN_RETRY;
    return r;
  }
  if (r.cme == 11) {
    r.kind = SIM_CPIN_PIN;
    return r;
  }
  if (r.cme == 12) {
    r.kind = SIM_CPIN_PUK;
    return r;
  }
  if (r.cme >= 0 || hasTok(text, "ERROR")) r.kind = SIM_CPIN_ERROR;
  else r.kind = SIM_CPIN_RETRY;
  return r;
}

bool simCpinAgain(SimCpinKind kind, uint32_t elapsedMs) {
  if (elapsedMs >= SIM_CPIN_BUDGET_MS) return false;
  return kind == SIM_CPIN_MISSING || kind == SIM_CPIN_RETRY || kind == SIM_CPIN_ERROR ||
         kind == SIM_CPIN_NONE;
}

static bool pairAfter(const char* text, const char* tag, int* a, int* b) {
  if (!text || !tag || !a || !b) return false;
  const char* p = strstr(text, tag);
  if (!p) return false;
  p += strlen(tag);
  while (*p == ' ' || *p == '\t') p++;
  int x = 0, y = 0;
  if (sscanf(p, "%d,%d", &x, &y) != 2) return false;
  *a = x;
  *b = y;
  return true;
}

bool simParseQsimstat(const char* text, int* enable, int* inserted) {
  return pairAfter(text, "+QSIMSTAT:", enable, inserted);
}

bool simParseQsimdet(const char* text, int* enable, int* level) {
  return pairAfter(text, "+QSIMDET:", enable, level);
}

bool simIccidLast4(const char* text, char out[5]) {
  if (!out) return false;
  out[0] = 0;
  if (!text) return false;
  const char* p = strstr(text, "+QCCID:");
  if (p) {
    p += 7;
    while (*p == ' ' || *p == '\t') p++;
  } else {
    p = text;
  }
  char dig[24];
  int n = 0;
  for (; *p && *p != '\r' && *p != '\n' && n < (int)sizeof(dig) - 1; p++) {
    if (*p >= '0' && *p <= '9') dig[n++] = *p;
    else if (*p == 'F' || *p == 'f') dig[n++] = 'F';
    else if (n) break;
    else if (*p == ' ' || *p == '\t') continue;
    else if (n == 0 && p != text && !strstr(text, "+QCCID:")) break;
  }
  if (n >= 1 && dig[n - 1] == 'F') n--;
  if (n < 4 || n > 22) return false;
  memcpy(out, dig + (n - 4), 4);
  out[4] = 0;
  return true;
}

bool simDetParse(const char* text, SimDetMode* mode) {
  if (!mode) return false;
  if (!text) return false;
  while (*text == ' ') text++;
  if (strcmp(text, "auto") == 0) {
    *mode = SIMDET_AUTO;
    return true;
  }
  if (strcmp(text, "on") == 0) {
    *mode = SIMDET_ON;
    return true;
  }
  if (strcmp(text, "off") == 0) {
    *mode = SIMDET_OFF;
    return true;
  }
  return false;
}

const char* simDetName(SimDetMode mode) {
  if (mode == SIMDET_ON) return "on";
  if (mode == SIMDET_OFF) return "off";
  return "auto";
}

bool simShouldClearDet(SimDetMode mode, SimCpinKind kind, int detEnable, int alreadyTried) {
  if (alreadyTried) return false;
  if (detEnable != 1) return false;
  if (mode == SIMDET_ON) return false;
  if (mode == SIMDET_OFF) return true;
  return kind == SIM_CPIN_MISSING;
}

uint32_t simFastDelayMs(unsigned fails) {
  if (fails == 0) return 30000u;
  if (fails == 1) return 60000u;
  if (fails == 2) return 120000u;
  return 300000u;
}

uint32_t simRetryDelayMs(int reasonFast, uint32_t ageMs, unsigned fails, uint32_t normalMs) {
  if (reasonFast && ageMs < SIM_FAST_HOUR_MS) return simFastDelayMs(fails);
  return normalMs;
}

int simReasonIsFast(const char* why) {
  if (!why) return 0;
  if (strcmp(why, "sim missing") == 0) return 1;
  if (strcmp(why, "sim not ready") == 0) return 1;
  if (strcmp(why, "sim pin") == 0) return 1;
  if (strcmp(why, "sim puk") == 0) return 1;
  if (strcmp(why, "sim failure") == 0) return 1;
  return 0;
}

const char* simFailReason(SimCpinKind kind) {
  if (kind == SIM_CPIN_PIN) return "sim pin";
  if (kind == SIM_CPIN_PUK) return "sim puk";
  if (kind == SIM_CPIN_MISSING) return "sim missing";
  return "sim not ready";
}

bool simParseQinistat(const char* text, int* status) {
  if (!text || !status) return false;
  const char* p = strstr(text, "+QINISTAT:");
  if (!p) return false;
  p += 10;
  while (*p == ' ' || *p == '\t') p++;
  if (*p < '0' || *p > '9') return false;
  *status = atoi(p);
  return true;
}

int simMissingUserLine(int cme, char* dst, size_t cap) {
  if (!dst || cap < 8) return -1;
  int n;
  if (cme < 0) {
    n = snprintf(dst, cap,
                 "SIM not detected (CPIN not inserted): reseat the SIM and check it is a nano-SIM "
                 "seated the right way up (check the RAK5860 SIM slot)");
  } else {
    n = snprintf(dst, cap,
                 "SIM not detected (CPIN not inserted, CME %d): reseat the SIM and check it is a "
                 "nano-SIM seated the right way up (check the RAK5860 SIM slot)",
                 cme);
  }
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

// The modem stays at CFUN=1. This used to choose a short powered hold during
// fast SIM retries. Beta.1 never powers the modem off for those retries, so
// the return stays 0 and the caller ignores it.
int simHoldPower(int reasonFast, uint32_t ageMs) {
  if (!reasonFast) return 0;
  if (ageMs >= SIM_FAST_HOUR_MS) return 0;
  return 0;
}

void simSnapInit(SimSnap* s) {
  if (!s) return;
  memset(s, 0, sizeof(*s));
  memcpy(s->state, "unknown", 8);
  s->cme = -1;
  s->cereg = -1;
  s->csq = 99;
  s->statEn = -1;
  s->statIns = -1;
  s->detEn = -1;
  s->detLvl = -1;
  s->qini = -1;
}

const char* simSnapShort(const SimSnap* s) {
  if (!s || !s->state[0]) return "unk";
  if (strcmp(s->state, "ready") == 0) return "rdy";
  if (strcmp(s->state, "not inserted") == 0) return "miss";
  if (strcmp(s->state, "pin") == 0) return "pin";
  if (strcmp(s->state, "puk") == 0) return "puk";
  if (strcmp(s->state, "not ready") == 0) return "nry";
  if (strcmp(s->state, "unknown") == 0) return "unk";
  return "err";
}

static void putStateName(char* dst, SimCpinKind kind) {
  const char* n = "error";
  if (kind == SIM_CPIN_READY) n = "ready";
  else if (kind == SIM_CPIN_MISSING) n = "not inserted";
  else if (kind == SIM_CPIN_PIN) n = "pin";
  else if (kind == SIM_CPIN_PUK) n = "puk";
  else if (kind == SIM_CPIN_RETRY) n = "not ready";
  else if (kind == SIM_CPIN_NONE) n = "error";
  snprintf(dst, 16, "%s", n);
}

void simSnapSetCpin(SimSnap* s, const SimCpinParse* p) {
  if (!s || !p) return;
  s->cme = p->cme;
  putStateName(s->state, p->kind);
}

int simFormatLines(const SimSnap* s, char* dst, size_t cap) {
  if (!s || !dst || cap < 8) return -1;
  char cme[16];
  if (s->cme < 0) snprintf(cme, sizeof(cme), "-");
  else snprintf(cme, sizeof(cme), "%d", s->cme);
  const char* icc = s->iccid4[0] ? s->iccid4 : "-";
  char reg[16];
  if (s->cereg < 0) snprintf(reg, sizeof(reg), "-");
  else snprintf(reg, sizeof(reg), "%d", s->cereg);
  char rf[48];
  if (s->haveRf) snprintf(rf, sizeof(rf), "rsrp=%d rsrq=%d", s->rsrp, s->rsrq);
  else snprintf(rf, sizeof(rf), "rsrp=- rsrq=-");
  const char* op = s->op[0] ? s->op : "-";
  char qs[24];
  char qd[24];
  if (s->statEn < 0) snprintf(qs, sizeof(qs), "-");
  else snprintf(qs, sizeof(qs), "%d,%d", s->statEn, s->statIns);
  if (s->detEn < 0) snprintf(qd, sizeof(qd), "-");
  else snprintf(qd, sizeof(qd), "%d,%d", s->detEn, s->detLvl);
  char qi[16];
  if (s->qini < 0) snprintf(qi, sizeof(qi), "-");
  else snprintf(qi, sizeof(qi), "%d", s->qini);
  int n = snprintf(dst, cap, "sim=%s cme=%s iccid=%s\nreg=%s csq=%d %s op=%.24s\nqsimstat=%s qsimdet=%s qini=%s",
                   s->state[0] ? s->state : "unknown", cme, icc, reg, s->csq, rf, op, qs, qd, qi);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

int simFormatMsg(char* dst, size_t cap, const char* meshVer, const char* result, const SimSnap* s) {
  if (!dst || cap < 8) return -1;
  SimSnap tmp;
  if (!s) {
    simSnapInit(&tmp);
    s = &tmp;
  }
  char cme[16];
  if (s->cme < 0) snprintf(cme, sizeof(cme), "-");
  else snprintf(cme, sizeof(cme), "%d", s->cme);
  const char* icc = s->iccid4[0] ? s->iccid4 : "-";
  char reg[16];
  if (s->cereg < 0) snprintf(reg, sizeof(reg), "-");
  else snprintf(reg, sizeof(reg), "%d", s->cereg);
  char rs[24];
  if (s->haveRf) snprintf(rs, sizeof(rs), "rsrp=%d rsrq=%d", s->rsrp, s->rsrq);
  else snprintf(rs, sizeof(rs), "rsrp=- rsrq=-");
  char qs[16];
  char qd[16];
  if (s->statEn < 0) snprintf(qs, sizeof(qs), "-");
  else snprintf(qs, sizeof(qs), "%d,%d", s->statEn, s->statIns);
  if (s->detEn < 0) snprintf(qd, sizeof(qd), "-");
  else snprintf(qd, sizeof(qd), "%d,%d", s->detEn, s->detLvl);
  char qi[16];
  if (s->qini < 0) snprintf(qi, sizeof(qi), "-");
  else snprintf(qi, sizeof(qi), "%d", s->qini);
  int n = snprintf(dst, cap,
                   "meshcore %.16s %.22s sim=%s cme=%s iccid=%s reg=%s csq=%d %s op=%.16s qs=%s qd=%s qi=%s",
                   meshVer ? meshVer : "", result && result[0] ? result : "boot",
                   s->state[0] ? s->state : "unknown", cme, icc, reg, s->csq, rs,
                   s->op[0] ? s->op : "-", qs, qd, qi);
  if (n < 0) return -1;
  if ((size_t)n >= cap) n = (int)cap - 1;
  if (n > 179) {
    dst[179] = 0;
    n = 179;
  }
  return n;
}

int simCmeRetryable(int cme) { return cme == 13 || cme == 14; }

int simCmdRetry(int cme, int failsSoFar) {
  if (!simCmeRetryable(cme)) return 0;
  if (failsSoFar < 0) failsSoFar = 0;
  if (failsSoFar >= 3) return 0;
  return 1;
}

int simQiniCpinReady(int status) { return status >= 0 && (status & 1) != 0; }

SimGateAct simGateAct(const SimCpinParse* cpin, int qini, uint32_t elapsedMs) {
  SimCpinKind kind = cpin ? cpin->kind : SIM_CPIN_NONE;
  int cme = cpin ? cpin->cme : -1;
  if (kind == SIM_CPIN_PIN) return SIM_GATE_PIN;
  if (kind == SIM_CPIN_PUK) return SIM_GATE_PUK;
  if (kind == SIM_CPIN_READY) return SIM_GATE_READY;
  if (simQiniCpinReady(qini)) return SIM_GATE_READY;
  if (elapsedMs >= SIM_CPIN_BUDGET_MS) {
    if (kind == SIM_CPIN_MISSING || cme == 10) return SIM_GATE_MISSING;
    return SIM_GATE_NOT_READY;
  }
  return SIM_GATE_WAIT;
}

int simIccidFailNote(int cme, char* dst, size_t cap) {
  if (!dst || cap < 8) return -1;
  int n = snprintf(dst, cap, "iccid: cme %d", cme);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

void simTrackInit(SimTrack* t) {
  if (!t) return;
  memset(t, 0, sizeof(*t));
  memcpy(t->state, "unknown", 8);
  t->cme = -1;
}

static void trackSetState(SimTrack* t, SimCpinKind kind) {
  const char* n = "error";
  if (kind == SIM_CPIN_READY) n = "ready";
  else if (kind == SIM_CPIN_MISSING) n = "not inserted";
  else if (kind == SIM_CPIN_PIN) n = "pin";
  else if (kind == SIM_CPIN_PUK) n = "puk";
  else if (kind == SIM_CPIN_RETRY) n = "not ready";
  snprintf(t->state, sizeof(t->state), "%s", n);
}

static void trackOpenFail(SimTrack* t, int cme, uint32_t nowMs) {
  t->cme = cme;
  t->lastCmeMs = nowMs;
  if (t->lastReadyMs) t->flap = 1;
  if (!t->failOpen) {
    if (t->failCount < 65535) t->failCount++;
    t->failOpen = 1;
  }
}

void simTrackOnCpin(SimTrack* t, const SimCpinParse* p, uint32_t nowMs) {
  if (!t || !p) return;
  if (p->cme >= 0) {
    t->cme = p->cme;
    t->lastCmeMs = nowMs;
  }
  trackSetState(t, p->kind);
  if (p->kind == SIM_CPIN_READY) {
    t->lastReadyMs = nowMs;
    t->flap = 0;
    t->failOpen = 0;
    return;
  }
  if (p->cme == 13 || p->cme == 14) trackOpenFail(t, p->cme, nowMs);
}

void simTrackNoteCme(SimTrack* t, int cme, uint32_t nowMs) {
  if (!t) return;
  t->cme = cme;
  t->lastCmeMs = nowMs;
  if (cme == 13 || cme == 14) trackOpenFail(t, cme, nowMs);
}

void simTrackOnIccid(SimTrack* t, const char* iccid, uint32_t nowMs) {
  if (!t || !iccid || !iccid[0]) return;
  snprintf(t->iccid, sizeof(t->iccid), "%s", iccid);
  t->iccidMs = nowMs;
}

static void ageLong(uint32_t deltaMs, char* dst, size_t cap) {
  uint32_t s = deltaMs / 1000u;
  if (s < 60) snprintf(dst, cap, "%lu s", (unsigned long)s);
  else if (s < 3600) snprintf(dst, cap, "%lu min", (unsigned long)(s / 60u));
  else snprintf(dst, cap, "%lu h", (unsigned long)(s / 3600u));
}

static void ageCompact(uint32_t deltaMs, char* dst, size_t cap) {
  uint32_t s = deltaMs / 1000u;
  if (s < 60) snprintf(dst, cap, "%lus", (unsigned long)s);
  else if (s < 3600) snprintf(dst, cap, "%lum", (unsigned long)(s / 60u));
  else snprintf(dst, cap, "%luh", (unsigned long)(s / 3600u));
}

int simTrackFlapLine(const SimTrack* t, uint32_t nowMs, char* dst, size_t cap) {
  if (!dst || cap < 8) return -1;
  dst[0] = 0;
  if (!t || !t->flap) return 0;
  char age[16];
  uint32_t delta = 0;
  if (t->lastReadyMs && nowMs >= t->lastReadyMs) delta = nowMs - t->lastReadyMs;
  ageLong(delta, age, sizeof(age));
  int cme = t->cme >= 0 ? t->cme : 0;
  int n = snprintf(dst, cap, "SIM unstable: ready %s ago, then CME %d", age, cme);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

const char* simTrackHint() { return "reseat the SIM or try another card"; }

int simStatusSuffix(const SimTrack* t, uint32_t nowMs, char* dst, size_t cap) {
  if (!dst || cap < 8) return -1;
  char age[16];
  if (!t || !t->lastReadyMs || nowMs < t->lastReadyMs) snprintf(age, sizeof(age), "-");
  else ageCompact(nowMs - t->lastReadyMs, age, sizeof(age));
  unsigned sf = t ? t->failCount : 0;
  int n;
  if (t && t->flap && t->cme >= 0) {
    n = snprintf(dst, cap, " ago=%s sf=%u flap=%d", age, sf, t->cme);
  } else {
    n = snprintf(dst, cap, " ago=%s sf=%u", age, sf);
  }
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

int simStatusJoin(const char* base, const SimTrack* t, uint32_t nowMs, char* dst, size_t cap) {
  if (!dst || cap < 2) return -1;
  if (!base) base = "";
  size_t bl = strlen(base);
  if (bl >= cap) {
    memcpy(dst, base, cap - 1);
    dst[cap - 1] = 0;
    return (int)(cap - 1);
  }
  memcpy(dst, base, bl);
  dst[bl] = 0;
  char suf[48];
  int sn = simStatusSuffix(t, nowMs, suf, sizeof(suf));
  if (sn > 0 && bl + (size_t)sn < cap) {
    memcpy(dst + bl, suf, (size_t)sn + 1);
    return (int)(bl + (size_t)sn);
  }
  return (int)bl;
}

int simFormatMsgTrack(char* dst, size_t cap, const char* meshVer, const char* result, const SimSnap* s,
                      const SimTrack* t, uint32_t nowMs) {
  int n = simFormatMsg(dst, cap, meshVer, result, s);
  if (n < 0) return n;
  char suf[48];
  int sn = simStatusSuffix(t, nowMs, suf, sizeof(suf));
  if (sn > 0 && (size_t)n + (size_t)sn < cap && n + sn <= 179) {
    memcpy(dst + n, suf, (size_t)sn + 1);
    n += sn;
  }
  if (n > 179) {
    dst[179] = 0;
    n = 179;
  }
  return n;
}

int modemResetDecide(int sawRdy, int atOk, uint32_t elapsedMs, int alreadyCycled) {
  if (sawRdy || atOk) return 1;
  if (elapsedMs < MODEM_RESET_WAIT_MS) return 0;
  if (!alreadyCycled) return 2;
  return 3;
}

uint32_t modemOffWaitMs(uint32_t offStamp, uint32_t nowMs) {
  if (offStamp == 0) return 0;
  uint32_t elapsed = (uint32_t)(nowMs - offStamp);
  if (elapsed >= MODEM_MIN_OFF_MS) return 0;
  return MODEM_MIN_OFF_MS - elapsed;
}

int lteIdleOffLine(uint32_t sec, char* dst, size_t cap) {
  if (!dst || cap < 8) return -1;
  int n = snprintf(dst, cap, "modem stays on: idle timeout %lu s; AT session ended", (unsigned long)sec);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}
