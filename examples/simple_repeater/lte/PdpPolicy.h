#pragma once

// Beta.3 rolling fix. Pure C++11. No Arduino. Host-tested (tools/rak-lte/test_pdp_policy.cpp).
//
// Policy for the data context (PDP) that a check-in and an update job share:
//  - DNS settle: after a lookup miss, wait for registration and the context, then look up again
//    before the context is torn down. DNS still comes only from the network (CGCONTRDP).
//  - Context reuse: a check-in or update job keeps an active, registered context that the last good
//    check-in used, instead of AT+QIDEACT / QIACT at the start of every session.
//  - Failed update follow-up: one short check-in, never a loop.
//  - Status message: the check-in message never carries the previous session's failure.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// ---- DNS settle (TlsSock.cpp) ----
enum : int { LTE_DNS_SETTLE_ROUNDS = 2 };                // extra lookup rounds after the first miss
enum : uint32_t { LTE_DNS_SETTLE_PAUSE_MS = 3000UL };    // pause before each extra round, and between registration polls
enum : uint32_t { LTE_DNS_SETTLE_REG_MS = 45000UL };     // longest wait for registration per extra round
enum : uint32_t { LTE_DNS_ROUND_MS = 14000UL };          // room one extra lookup round needs (two servers, one try each)

// +CEREG: <n>,<stat>[,...] (or "+CEREG: <stat>"). -1 when there is no number.
static inline int lteParseCeregStat(const char* resp) {
  const char* c = resp ? strstr(resp, "+CEREG:") : nullptr;
  if (!c) return -1;
  c += 7;
  while (*c == ' ') c++;
  const char* q = strchr(c, ',');
  const char* d = q ? q + 1 : c;
  while (*d == ' ') d++;
  if (*d >= '0' && *d <= '9') return *d - '0';
  return -1;
}

static inline bool lteRegOk(int stat) { return stat == 1 || stat == 5; }

// True when AT+QIACT? lists context 1 as active with an address: +QIACT: 1,1,1,"10.1.2.3"
static inline bool lteCtxActiveText(const char* resp) {
  const char* p = resp ? strstr(resp, "+QIACT: 1,1,1,\"") : nullptr;
  if (!p) return false;
  p += 15;
  if (*p == '"' || *p == 0) return false;
  if (strncmp(p, "0.0.0.0", 7) == 0) return false;
  return true;
}

// Another lookup round after a miss? roundsDone counts the extra rounds already run.
static inline bool lteDnsSettleAgain(int roundsDone, uint32_t usedMs, uint32_t limitMs) {
  if (roundsDone >= LTE_DNS_SETTLE_ROUNDS) return false;
  if (usedMs >= limitMs) return false;
  return (limitMs - usedMs) > (LTE_DNS_SETTLE_PAUSE_MS + LTE_DNS_ROUND_MS);
}

// ---- Context reuse (check-in step 5, update job start) ----
// active: AT+QIACT? answered with context 1 up and an address. reg: last +CEREG stat (-1 unknown).
// lastOk: the previous check-in finished ok. apnSame: the context uses the APN this session wants.
static inline bool lteCtxReuseOk(bool active, int reg, bool lastOk, bool apnSame) {
  return active && lteRegOk(reg) && lastOk && apnSame;
}

// An update job started right after a good check-in may use that check-in's context.
enum : uint32_t { LTE_OTA_REUSE_MS = 180000UL };
static inline bool lteOtaCtxFresh(bool haveOk, uint32_t lastOkMs, uint32_t nowMs) {
  return haveOk && (uint32_t)(nowMs - lastOkMs) <= LTE_OTA_REUSE_MS;
}

// ---- Failed update follow-up check-in ----
enum : uint32_t { LTE_OTA_FOLLOW_DELAY_MS = 20000UL };    // check-in this long after the failure
enum : uint32_t { LTE_OTA_FOLLOW_GUARD_MS = 600000UL };   // at most one follow-up per 10 minutes
static inline bool lteOtaFollowAllowed(bool haveLast, uint32_t lastMs, uint32_t nowMs) {
  return !haveLast || (uint32_t)(nowMs - lastMs) >= LTE_OTA_FOLLOW_GUARD_MS;
}
// The check-in due time after a failed update: soon, but never later than it already was.
static inline uint32_t lteOtaFollowDue(uint32_t due, uint32_t nowMs) {
  uint32_t soon = nowMs + LTE_OTA_FOLLOW_DELAY_MS;
  if (soon == 0) soon = 1;
  if (due == 0 || (int32_t)(due - soon) > 0) return soon;
  return due;
}

// ---- Status message result word ----
// The status post is built in the middle of a session, before it has a result of its own.
// Until this session sets one, the previous session's failure ("session timeout") must not be
// reported as if it were this one. A repeater that never finished a session stays "boot".
static inline const char* lteMsgResultWord(bool sessionHasResult, const char* lastResult) {
  bool have = lastResult && lastResult[0];
  if (sessionHasResult) return have ? lastResult : "boot";
  return have ? "ok" : "boot";
}

// ---- UDP wake listener around a check-in ----
// The listener socket is lost only when the modem is off or powering up. An AT command in flight
// (the modem driver is busy, not Ready) does not close it. Treating "busy" as "lost" marked the
// listener down on every check-in and forced a close/open of UDP 4010 right before DNS and TLS.
enum : int { LTE_MODEM_DOWN = 0, LTE_MODEM_IDLE = 1, LTE_MODEM_AT = 2 };
static inline bool ltePushSocketLost(int link) { return link == LTE_MODEM_DOWN; }

// Listener work (close/open) allowed before the check-in HTTPS requests. A kept data context keeps
// its listener: nothing is closed or opened before DNS/TLS, and a listener that is really down is
// opened again by the idle loop after the check-in. After a context rebuild in this session the
// QIDEACT closed it, so it is opened again before the next request.
static inline bool ltePushWorkBeforeHttp(bool ctxKept, int rebuilds) {
  return !ctxKept || rebuilds > 0;
}
