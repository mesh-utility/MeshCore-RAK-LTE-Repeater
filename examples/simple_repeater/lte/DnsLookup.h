#pragma once

// One DNS lookup round on a data context (RAK LTE repeater), under ONE hard deadline.
// Pure C++11, no Arduino. The modem work is behind an Ops object so the host test
// (tools/rak-lte/test_dns_lookup.cpp) can run the real control flow against a fake modem.
//
// Bench 2026-12-17 (ed7451d3): the first lookup on a stale context still took 42 s and 60 s,
// although the UDP open/send/wait were capped, because the rest of the round had its own long
// timeouts: AT+CGCONTRDP (8 s), AT+QICLOSE before and after each server (8 s each), AT+QIRD
// (10 s). Now the whole round is one budget (LTE_DNS_FIRST_CAP_MS) and:
//  - every AT command in it gets min(its normal timeout, time left);
//  - nothing new starts with less than LTE_DNS_MIN_STEP_MS left (the round returns "no answer" and
//    the check-in rebuilds the context);
//  - the only command allowed past the deadline is the final QICLOSE: 1-2 s, and skipped entirely
//    when the network dropped the context (the socket died with it);
//  - +QIURC: "pdpdeact" ends the round at once (Ops::pdpDeact), including in the middle of a
//    command, so the second server is never tried on a context the network already took away.
// Worst case: LTE_DNS_FIRST_CAP_MS + 1 s (a final QICLOSE with nothing left).
// DNS comes only from the network (AT+CGCONTRDP). No public server, no cached address.
//
// Ops:
//   uint32_t now();                                   millis
//   bool     pdpDeact();                              a new pdpdeact URC since the context came up
//   bool     networkDns(uint32_t ms, char* d1, size_t c1, char* d2, size_t c2);   AT+CGCONTRDP=1
//   void     closeUdp(uint32_t ms);                   AT+QICLOSE of the lookup socket
//   bool     openUdp(const char* server, uint32_t ms);  AT+QIOPEN UDP to <server>:53, URC, err 0
//   bool     sendQuery(uint32_t ms);                  AT+QISENDEX of the query
//   int      readAnswer(uint32_t ms);                 AT+QIRD: 1 answer parsed, 0 nothing yet, -1 error
//   void     pause(uint32_t ms);                      sleep

#include <stddef.h>
#include <stdint.h>

#include "PdpPolicy.h"

enum LteDnsOutcome : int {
  LTE_DNS_OK = 0,
  LTE_DNS_NO_ANSWER = 1,   // budget spent, or no server answered
  LTE_DNS_PDPDEACT = 2,    // the network dropped the context: rebuild now
  LTE_DNS_NO_SERVER = 3,   // CGCONTRDP gave no DNS server
  LTE_DNS_UDP_OPEN = 4     // no answer, and the UDP socket would not open
};

enum : uint32_t { LTE_DNS_CLOSE_MAX_MS = 2000UL };  // QICLOSE of the lookup socket
enum : uint32_t { LTE_DNS_CLOSE_MIN_MS = 1000UL };  // ... and the floor when the budget is spent
enum : uint32_t { LTE_DNS_RECV_WAIT_MS = 4000UL };  // wait for one query's answer

// Timeout for the lookup socket's FINAL QICLOSE: at most 2 s, at least 1 s, otherwise what is left.
// The only command that may run past the deadline, and then only by under 1 s.
static inline uint32_t lteDnsCloseMs(uint32_t leftMs) {
  if (leftMs > LTE_DNS_CLOSE_MAX_MS) return LTE_DNS_CLOSE_MAX_MS;
  if (leftMs < LTE_DNS_CLOSE_MIN_MS) return LTE_DNS_CLOSE_MIN_MS;
  return leftMs;
}

// After a failed round: is it worth asking the modem for CEREG and settling (modem searching)?
// Not after pdpdeact (the context is gone: rebuild now), and not with the budget spent.
static inline bool lteDnsMissCheckReg(int outcome, uint32_t leftMs) {
  return outcome != LTE_DNS_PDPDEACT && outcome != LTE_DNS_NO_SERVER && leftMs >= LTE_DNS_MIN_STEP_MS + LTE_DNS_MIN_STEP_MS / 2;
}

// Timeout for one AT command inside the round: normal limit cut to the time left. 0 = none left.
static inline uint32_t lteDnsAt(uint32_t normalMs, uint32_t leftMs) {
  return normalMs < leftMs ? normalMs : leftMs;
}

// attempts: query sends per server. *leftMsOut: budget left when the round ended.
template <class Ops>
int lteDnsRound(Ops& o, uint32_t capMs, int attempts, char* d1, size_t c1, char* d2, size_t c2, uint32_t* leftMsOut) {
  const uint32_t t0 = o.now();
  uint32_t left;
  int outcome = LTE_DNS_NO_ANSWER;
  bool openFailed = false;
  bool anyOpened = false;
  struct Fin {
    uint32_t* out; uint32_t t0; uint32_t cap; Ops* o;
    ~Fin() { if (out) *out = lteDnsLeftMs(t0, o->now(), cap); }
  } fin = {leftMsOut, t0, capMs, &o};

  if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
  if (!o.networkDns(lteDnsAt(8000UL, lteDnsLeftMs(t0, o.now(), capMs)), d1, c1, d2, c2)) {
    if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
    return lteDnsLeftMs(t0, o.now(), capMs) == 0 ? LTE_DNS_NO_ANSWER : LTE_DNS_NO_SERVER;
  }
  if (o.pdpDeact()) return LTE_DNS_PDPDEACT;

  const char* srv[2] = {d1, d2};
  const int nServers = (d2 && d2[0]) ? 2 : 1;
  for (int i = 0; i < nServers; i++) {
    left = lteDnsLeftMs(t0, o.now(), capMs);
    if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
    if (left < LTE_DNS_MIN_STEP_MS + LTE_DNS_MIN_STEP_MS / 2) break;  // not enough left for another server
    // Even split of what is left, so a dead first server cannot take the second one's turn.
    const uint32_t sEnd = o.now() + lteDnsServerShareMs(left, nServers - i);
    auto sLeft = [&]() -> uint32_t {
      uint32_t n = o.now();
      return (int32_t)(sEnd - n) > 0 ? (uint32_t)(sEnd - n) : 0;
    };
    auto cutToBudget = [&](uint32_t s) -> uint32_t {
      uint32_t b = lteDnsLeftMs(t0, o.now(), capMs);
      return s < b ? s : b;
    };
    if (i == 0) {
      // A leftover socket from an earlier round. Nothing open: ERROR at once. Never past the budget.
      uint32_t pc = lteDnsAt(LTE_DNS_CLOSE_MAX_MS, cutToBudget(sLeft()));
      if (pc >= LTE_DNS_MIN_STEP_MS) o.closeUdp(pc);
      if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
    }
    uint32_t openMs = lteDnsAt(20000UL, cutToBudget(sLeft()));
    if (openMs < LTE_DNS_MIN_STEP_MS || !o.openUdp(srv[i], openMs)) {
      if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
      openFailed = true;
      o.closeUdp(lteDnsCloseMs(cutToBudget(sLeft())));
      continue;
    }
    anyOpened = true;
    bool ok = false;
    for (int a = 0; a < attempts && !ok; a++) {
      uint32_t sl = cutToBudget(sLeft());
      if (sl < LTE_DNS_MIN_STEP_MS) break;
      if (!o.sendQuery(lteDnsAt(30000UL, sl))) {
        if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
        break;
      }
      if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
      const uint32_t w0 = o.now();
      while ((uint32_t)(o.now() - w0) < LTE_DNS_RECV_WAIT_MS) {
        sl = cutToBudget(sLeft());
        if (sl < LTE_DNS_MIN_STEP_MS) break;
        int g = o.readAnswer(lteDnsAt(10000UL, sl));
        if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
        if (g < 0) break;
        if (g > 0) { ok = true; break; }
        o.pause(200UL);
        if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
      }
    }
    o.closeUdp(lteDnsCloseMs(cutToBudget(sLeft())));
    if (o.pdpDeact()) return LTE_DNS_PDPDEACT;
    if (ok) {
      outcome = LTE_DNS_OK;
      break;
    }
  }
  if (outcome != LTE_DNS_OK && openFailed && !anyOpened) outcome = LTE_DNS_UDP_OPEN;
  return outcome;
}

