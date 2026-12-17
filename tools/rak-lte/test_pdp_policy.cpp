// Host test for PdpPolicy.h (DNS settle, check-in context rebuild vs update-job reuse, first DNS cap,
// failed-update follow-up, status message word, UDP listener socket loss).
#include <stdio.h>
#include <string.h>

#include "PdpPolicy.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL pdp policy line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main() {
  CHECK(lteParseCeregStat("+CEREG: 0,5\r\n\r\nOK") == 5);
  CHECK(lteParseCeregStat("+CEREG: 2,2") == 2);
  CHECK(lteParseCeregStat("+CEREG: 0,1,\"1A2B\",\"0102\",7") == 1);
  CHECK(lteParseCeregStat("+CEREG: 5") == 5);
  CHECK(lteParseCeregStat("OK") == -1);
  CHECK(lteParseCeregStat(nullptr) == -1);
  CHECK(lteRegOk(1) && lteRegOk(5) && !lteRegOk(2) && !lteRegOk(3) && !lteRegOk(0) && !lteRegOk(-1));

  CHECK(lteCtxActiveText("+QIACT: 1,1,1,\"10.20.30.40\"\r\n\r\nOK"));
  CHECK(!lteCtxActiveText("OK"));
  CHECK(!lteCtxActiveText(""));
  CHECK(!lteCtxActiveText(nullptr));
  CHECK(!lteCtxActiveText("+QIACT: 1,0,1,\"10.20.30.40\""));
  CHECK(!lteCtxActiveText("+QIACT: 2,1,1,\"10.20.30.40\""));
  CHECK(!lteCtxActiveText("+QIACT: 1,1,1,\"0.0.0.0\""));
  CHECK(!lteCtxActiveText("+QIACT: 1,1,1,\"\""));

  // DNS settle: two extra rounds, only while the job limit leaves room.
  CHECK(lteDnsSettleAgain(0, 16000, 90000));
  CHECK(lteDnsSettleAgain(1, 40000, 90000));
  CHECK(!lteDnsSettleAgain(2, 40000, 90000));
  CHECK(!lteDnsSettleAgain(0, 80000, 90000));
  CHECK(!lteDnsSettleAgain(0, 91000, 90000));
  CHECK(!lteDnsSettleAgain(0, 90000 - 17000, 90000));
  CHECK(lteDnsSettleAgain(0, 90000 - 18000, 90000));

  // Check-in start never reuses a context from an earlier session (it goes stale on roaming SIMs
  // and stalls the first DNS lookup 49-62 s). Bench 2026-12-16/17: kept at 11 s worked, 1.5-4 min idle
  // never did, and a rebuild costs ~2 s. The update job still reuses right after a good check-in.
  CHECK(!lteCheckinStartReusesCtx());
  CHECK(lteOtaCtxFresh(true, 1000, 1000 + 11000));       // update job right after a good check-in: reuse
  CHECK(!lteOtaCtxFresh(true, 1000, 1000 + 4 * 60000));  // idle 4 min: not fresh
  CHECK(!lteOtaCtxFresh(false, 1000, 2000));             // last check-in failed: not fresh

  // Update job reuse window (millis wrap safe).
  CHECK(lteOtaCtxFresh(true, 1000, 2000));
  CHECK(lteOtaCtxFresh(true, 1000, 1000 + LTE_OTA_REUSE_MS));
  CHECK(!lteOtaCtxFresh(true, 1000, 1001 + LTE_OTA_REUSE_MS));
  CHECK(!lteOtaCtxFresh(false, 1000, 2000));
  CHECK(lteOtaCtxFresh(true, 0xFFFFFF00u, 0x100u));

  // Follow-up guard: one per 10 minutes.
  CHECK(lteOtaFollowAllowed(false, 0, 5));
  CHECK(!lteOtaFollowAllowed(true, 1000, 1000 + 599999));
  CHECK(lteOtaFollowAllowed(true, 1000, 1000 + 600000));
  CHECK(lteOtaFollowAllowed(true, 0xFFFFFF00u, 0xFFFFFF00u + 600000u));
  CHECK(!lteOtaFollowAllowed(true, 0xFFFFFF00u, 0x100u));
  // Due time: sooner wins, later is replaced, unset is set, never 0.
  CHECK(lteOtaFollowDue(1000000, 5000) == 5000 + LTE_OTA_FOLLOW_DELAY_MS);
  CHECK(lteOtaFollowDue(5000 + 1000, 5000) == 6000);
  CHECK(lteOtaFollowDue(0, 5000) == 5000 + LTE_OTA_FOLLOW_DELAY_MS);
  CHECK(lteOtaFollowDue(0, 0xFFFFFFFFu - LTE_OTA_FOLLOW_DELAY_MS) != 0);

  // Status message word.
  CHECK(strcmp(lteMsgResultWord(false, "session timeout"), "ok") == 0);
  CHECK(strcmp(lteMsgResultWord(false, "dns no answer"), "ok") == 0);
  CHECK(strcmp(lteMsgResultWord(false, ""), "boot") == 0);
  CHECK(strcmp(lteMsgResultWord(false, nullptr), "boot") == 0);
  CHECK(strcmp(lteMsgResultWord(true, "sim failure"), "sim failure") == 0);
  CHECK(strcmp(lteMsgResultWord(true, ""), "boot") == 0);

  // UDP 4010 listener: an AT command in flight does not drop the socket; off/powering does.
  CHECK(ltePushSocketLost(LTE_MODEM_DOWN));
  CHECK(!ltePushSocketLost(LTE_MODEM_IDLE));
  CHECK(!ltePushSocketLost(LTE_MODEM_AT));
  // The AT-in-flight bench sequence from c69962f7: the socket is not lost by busy/idle, only by a
  // modem power-down. A check-in now rebuilds the context at its start, so the listener (which lived
  // on the old context) is marked down there and opened again before the first request.
  {
    int up = 1;
    const int seq[] = {LTE_MODEM_AT, LTE_MODEM_IDLE, LTE_MODEM_AT, LTE_MODEM_AT, LTE_MODEM_IDLE};
    for (int i = 0; i < 5; i++) if (ltePushSocketLost(seq[i])) up = 0;
    CHECK(up == 1);
    if (ltePushSocketLost(LTE_MODEM_DOWN)) up = 0;
    CHECK(up == 0);
  }

  // DNS miss: registered means a dead bearer (rebuild now), searching means settle first.
  CHECK(!lteDnsSettleWorth(5));
  CHECK(!lteDnsSettleWorth(1));
  CHECK(lteDnsSettleWorth(2));
  CHECK(lteDnsSettleWorth(3));
  CHECK(lteDnsSettleWorth(0));
  CHECK(lteDnsSettleWorth(-1));

  // Rebuilds: two per check-in, each only with room left in the 180 s session.
  CHECK(lteRebuildAllowed(0, 20000, 180000));
  CHECK(lteRebuildAllowed(1, 60000, 180000));
  CHECK(!lteRebuildAllowed(2, 30000, 180000));
  CHECK(!lteRebuildAllowed(0, 120000, 180000));
  CHECK(lteRebuildAllowed(0, 119999, 180000));
  CHECK(!lteRebuildAllowed(0, 190000, 180000));
  CHECK(!lteRebuildAllowed(-1, 0, 180000));
  // Timeline with the fast path: first round ~17 s, rebuild 1 at ~20 s, a reselection drops it,
  // rebuild 2 at ~60 s still fits; a third never happens.
  {
    int rb = 0;
    if (lteRebuildAllowed(rb, 20000, 180000)) rb++;
    if (lteRebuildAllowed(rb, 60000, 180000)) rb++;
    CHECK(rb == 2);
    CHECK(!lteRebuildAllowed(rb, 80000, 180000));
  }

  // First DNS attempt cap: 15 s in all, both network servers, never 49-62 s.
  CHECK(LTE_DNS_FIRST_CAP_MS == 15000UL);
  CHECK(lteDnsLeftMs(1000, 1000, 15000) == 15000);
  CHECK(lteDnsLeftMs(1000, 1000 + 14999, 15000) == 1);
  CHECK(lteDnsLeftMs(1000, 1000 + 15000, 15000) == 0);
  CHECK(lteDnsLeftMs(1000, 1000 + 60000, 15000) == 0);                 // a 60 s stall is cut at 15 s
  CHECK(lteDnsLeftMs(0xFFFFFF00u, 0x100u, 15000) == 15000 - 0x200);    // millis wrap
  CHECK(lteDnsServerShareMs(15000, 2) == 7500);
  CHECK(lteDnsServerShareMs(15000, 1) == 15000);
  CHECK(lteDnsServerShareMs(15000, 0) == 15000);
  CHECK(lteDnsStepMs(20000, 7500) == 7500);   // QIOPEN 20 s is cut to the share
  CHECK(lteDnsStepMs(30000, 15000) == 15000);
  CHECK(lteDnsStepMs(4000, 9000) == 4000);
  CHECK(lteDnsStepMs(20000, 300) == LTE_DNS_MIN_STEP_MS);
  CHECK(lteDnsStepMs(20000, 0) == 0);
  {
    // Worst case: server 1 hangs its whole share, server 2 gets what is left. Each modem step is
    // cut to what is left, so the first lookup ends by ~15 s plus one 1 s minimum step.
    uint32_t t = 0, cap = LTE_DNS_FIRST_CAP_MS;
    uint32_t s1 = lteDnsServerShareMs(cap, 2);
    t += lteDnsStepMs(20000, lteDnsLeftMs(0, t, s1));       // QIOPEN of server 1 hangs the whole share
    CHECK(t == 7500);
    uint32_t left = lteDnsLeftMs(0, t, cap);
    CHECK(left == 7500);
    t += lteDnsStepMs(20000, left);                         // server 2 hangs too
    CHECK(t == 15000);
    CHECK(lteDnsLeftMs(0, t, cap) == 0);                    // spent: the check-in rebuilds the context
  }
  // Then the rebuild is still capped at two per session and fits the 180 s session.
  {
    int rb = 0;
    uint32_t el = 15000;                                    // first lookup missed at 15 s
    CHECK(lteDnsSettleWorth(5) == false);                   // registered: no settle, straight to rebuild
    if (lteRebuildAllowed(rb, el, 180000)) rb++;
    CHECK(rb == 1);
    el += 2000 + 15000;                                     // rebuild ~2 s, second lookup missed again
    if (lteRebuildAllowed(rb, el, 180000)) rb++;
    CHECK(rb == 2);
    CHECK(!lteRebuildAllowed(rb, el + 20000, 180000));
  }

  // PSM / eDRX read before write.
  CHECK(ltePsmOffText("\r\n+CPSMS: 0,,,\"00100100\",\"00000001\"\r\n\r\nOK\r\n"));
  CHECK(ltePsmOffText("+CPSMS: 0\r\nOK"));
  CHECK(!ltePsmOffText("+CPSMS: 1,,,\"00100100\",\"00000001\"\r\nOK"));
  CHECK(!ltePsmOffText("+CPSMS: 10\r\nOK"));
  CHECK(!ltePsmOffText("OK"));
  CHECK(!ltePsmOffText("ERROR"));
  CHECK(!ltePsmOffText(nullptr));
  CHECK(lteEdrxOffText("\r\nOK\r\n"));
  CHECK(lteEdrxOffText("+CEDRXS: 0\r\nOK"));
  CHECK(!lteEdrxOffText("+CEDRXS: 4,\"0010\"\r\nOK"));
  CHECK(!lteEdrxOffText("+CEDRXS: 0\r\n+CEDRXS: 5,\"0101\"\r\nOK"));
  CHECK(!lteEdrxOffText("ERROR"));
  CHECK(!lteEdrxOffText("+CME ERROR: 4"));
  CHECK(!lteEdrxOffText(nullptr));

  if (fails) return 1;
  printf("ok pdp policy\n");
  return 0;
}
