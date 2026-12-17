// Host test for PdpPolicy.h (DNS settle, context reuse, failed-update follow-up, status message word,
// UDP listener left alone on a kept context).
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

  // Context reuse needs every condition.
  CHECK(lteCtxReuseOk(true, 5, true, true, true, 11000));
  CHECK(lteCtxReuseOk(true, 1, true, true, true, LTE_CTX_KEEP_MS));
  CHECK(!lteCtxReuseOk(false, 5, true, true, true, 1000));
  CHECK(!lteCtxReuseOk(true, 2, true, true, true, 1000));
  CHECK(!lteCtxReuseOk(true, -1, true, true, true, 1000));
  CHECK(!lteCtxReuseOk(true, 5, false, true, true, 1000));
  CHECK(!lteCtxReuseOk(true, 5, true, false, true, 1000));
  CHECK(!lteCtxReuseOk(true, 5, true, true, false, 1000));             // operator changed: rebuild
  CHECK(!lteCtxReuseOk(true, 5, true, true, true, LTE_CTX_KEEP_MS + 1)); // idle too long: rebuild
  CHECK(!lteCtxReuseOk(true, 5, true, true, true, 0xFFFFFFFFu));      // no good check-in yet
  // Bench 2026-12-16 18:10 / 18:12: same APN, registered, last check-in ok, but ~3-4 min idle
  // and the operator changed (Verizon -> AT&T -> Verizon): both rebuild up front now.
  CHECK(!lteCtxReuseOk(true, 5, true, true, lteOpSame("AT&T", "Verizon Wireless"), 170000));
  CHECK(!lteCtxReuseOk(true, 5, true, true, lteOpSame("Verizon Wireless", "Verizon Wireless"), 160000 + 60000));
  CHECK(lteOpSame("T-Mobile", "T-Mobile"));
  CHECK(!lteOpSame("T-Mobile", "AT&T"));
  CHECK(!lteOpSame("", ""));
  CHECK(!lteOpSame(nullptr, "AT&T"));
  CHECK(!lteOpSame("AT&T", ""));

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
  // No listener close/open before the check-in HTTPS requests on a kept context.
  CHECK(!ltePushWorkBeforeHttp(true, 0));
  CHECK(ltePushWorkBeforeHttp(true, 1));    // the TLS-retry rebuild closed it: reopen
  CHECK(ltePushWorkBeforeHttp(false, 0));   // fresh context: open before the status post
  CHECK(ltePushWorkBeforeHttp(false, 1));

  // Bench sequence from c69962f7 (17:42:52 / 17:44:48): the listener was up after the last
  // check-in, the next check-in kept the context and sent AT commands (driver busy). The listener
  // must still be up at the first request, so nothing is closed or opened before DNS/TLS.
  {
    int up = 1;
    const int seq[] = {LTE_MODEM_AT, LTE_MODEM_IDLE, LTE_MODEM_AT, LTE_MODEM_AT, LTE_MODEM_IDLE};
    for (int i = 0; i < 5; i++) if (ltePushSocketLost(seq[i])) up = 0;
    CHECK(up == 1);
    bool kept = true;
    int rebuilds = 0;
    bool reopen = ltePushWorkBeforeHttp(kept, rebuilds) && !up;
    CHECK(!reopen);
    // A modem power cycle does drop it; the idle loop re-arms after the check-in.
    if (ltePushSocketLost(LTE_MODEM_DOWN)) up = 0;
    CHECK(up == 0);
    CHECK(!ltePushWorkBeforeHttp(kept, rebuilds));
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
