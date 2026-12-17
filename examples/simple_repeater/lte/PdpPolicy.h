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

// ---- Context reuse ----
// Seq 3945. A check-in keeps an active data context when a request on it worked a moment ago and
// the network has not dropped it since (no +QIURC "pdpdeact" after it came up). Anything else is
// rebuilt at check-in start (AT+QIDEACT / QICSGP / QIACT, or QIACT alone when none is active).
// Bench 2026-12-17 (22fb538a, seq 3944): the start-of-check-in AT+QIDEACT/QIACT on a context that had
// carried two good requests 7-14 s earlier answered in under 0.2 s, then the first lookup got no
// answer, the modem dropped registration (CEREG 2, then 3) about 15 s later and the network sent
// pdpdeact about 50 s after the QIDEACT; only after the re-attach did a new context carry data.
// Every bench check-in that did that (ed7451d3, 22fb538a) paid 55-85 s. Requests inside one
// check-in, and the update job right after one, have always worked on the kept context.
// A kept context that turns out dead costs the 15 s lookup cap, then the normal rebuild.
// The UDP 4010 listener lives on the context: kept with it, reopened after any rebuild.
enum : uint32_t { LTE_CTX_REUSE_MS = 60000UL };
static inline bool lteCheckinStartReusesCtx(bool active, bool goodValid, uint32_t goodMs, uint32_t nowMs,
                                            uint16_t ctxSeq, uint16_t seqNow, bool sameApn) {
  if (!active || !goodValid || !sameApn) return false;
  if (ctxSeq != seqNow) return false;  // the network dropped it (pdpdeact) since it came up
  return (uint32_t)(nowMs - goodMs) <= LTE_CTX_REUSE_MS;
}

// A pdpdeact since the context came up: it is gone on the network side. Rebuild before the next
// request instead of sending a DNS lookup into it (no 15 s wasted lookup round).
static inline bool ltePdpStale(uint16_t ctxSeq, uint16_t seqNow) { return ctxSeq != seqNow; }

// Rebuild, after registration is back (CEREG 1/5, CGATT 1): AT+QIACT? first. No active context:
// AT+QIACT alone (nothing to tear down). Active (or the query failed): AT+QIDEACT then AT+QIACT,
// as the TCP/IP manual asks after pdpdeact. No CGATT=0, no CFUN, no modem restart.
enum : int { LTE_PDP_ACT_ONLY = 1, LTE_PDP_DEACT_ACT = 2 };
static inline int lteRebuildPlan(bool probed, bool active) {
  return (probed && !active) ? LTE_PDP_ACT_ONLY : LTE_PDP_DEACT_ACT;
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

// ---- DNS miss on a registered modem ----
// A lookup round (both network servers) got no answer. Registered (CEREG 1/5): the bearer is dead
// (the bench showed the network tearing it down, "pdpdeact"), and the settle rounds only burned
// 46-52 s before the rebuild that always fixed it. Go to the rebuild now. Not registered: the modem
// is searching; wait for registration (settle) and look up again before tearing anything down.
static inline bool lteDnsSettleWorth(int reg) { return !lteRegOk(reg); }

// Data-context rebuilds per check-in: two, each only while the session leaves room for the rebuild,
// a registration wait and the request. A second one covers a reselection that drops the fresh
// context again; the check-in never restarts the modem.
enum : int { LTE_PDP_REBUILDS_MAX = 2 };
enum : uint32_t { LTE_PDP_REBUILD_ROOM_MS = 60000UL };
static inline bool lteRebuildAllowed(int rebuilds, uint32_t elapsedMs, uint32_t sessionMs) {
  if (rebuilds < 0 || rebuilds >= LTE_PDP_REBUILDS_MAX) return false;
  return elapsedMs < sessionMs && (sessionMs - elapsedMs) > LTE_PDP_REBUILD_ROOM_MS;
}

// ---- PSM / eDRX: read before write ----
// AT+CPSMS=0 / AT+CEDRXS=0 on every check-in can make the modem send a tracking-area update; on a
// multi-operator roaming SIM that was followed each time by a search (CEREG 2/3), an operator change
// and a torn-down context. Read first and write only when the setting is not already off.
// +CPSMS: <mode>,...  off when mode is 0.
static inline bool ltePsmOffText(const char* r) {
  if (!r) return false;
  const char* p = strstr(r, "+CPSMS:");
  if (!p) return false;
  p += 7;
  while (*p == ' ') p++;
  return p[0] == '0' && (p[1] == 0 || p[1] == ',' || p[1] == '\r' || p[1] == '\n');
}
// +CEDRXS: <AcT>,"<value>" per enabled access technology (27.007). Off: the read answered OK and no
// line names an access technology other than 0. Unsure means "write", the old behaviour.
static inline bool lteEdrxOffText(const char* r) {
  if (!r || !strstr(r, "OK")) return false;
  const char* p = r;
  while ((p = strstr(p, "+CEDRXS:")) != nullptr) {
    p += 8;
    while (*p == ' ') p++;
    if (*p >= '1' && *p <= '9') return false;
  }
  return true;
}

// ---- UDP wake listener around a check-in ----
// The listener socket is lost only when the modem is off or powering up. An AT command in flight
// (the modem driver is busy, not Ready) does not close it. Treating "busy" as "lost" marked the
// listener down on every check-in and forced a close/open of UDP 4010 right before DNS and TLS.
enum : int { LTE_MODEM_DOWN = 0, LTE_MODEM_IDLE = 1, LTE_MODEM_AT = 2 };
static inline bool ltePushSocketLost(int link) { return link == LTE_MODEM_DOWN; }

// ---- First DNS attempt cap ----
// A lookup round (AT+CGCONTRDP, then both network DNS servers: no public server, no cached address)
// takes at most 15 s in all, every AT command included (see DnsLookup.h). Bench check-ins spent
// 42-62 s on it before the rebuild that fixed it. When the cap runs out, or the network drops the
// context (+QIURC "pdpdeact"), the lookup fails and the check-in rebuilds the context
// (lteRebuildAllowed, two per session).
enum : uint32_t { LTE_DNS_FIRST_CAP_MS = 15000UL };
enum : uint32_t { LTE_DNS_MIN_STEP_MS = 1000UL };  // less than this left: do not start another AT command

// Milliseconds left of capMs since startMs (wrap safe). 0 when spent.
static inline uint32_t lteDnsLeftMs(uint32_t startMs, uint32_t nowMs, uint32_t capMs) {
  uint32_t used = (uint32_t)(nowMs - startMs);
  return used >= capMs ? 0 : capMs - used;
}

// Share for the server about to be tried when serversLeft (1 or 2) servers remain: an even split of
// what is left, so a first server that never answers cannot eat the second one's turn.
static inline uint32_t lteDnsServerShareMs(uint32_t leftMs, int serversLeft) {
  if (serversLeft < 1) serversLeft = 1;
  return leftMs / (uint32_t)serversLeft;
}
