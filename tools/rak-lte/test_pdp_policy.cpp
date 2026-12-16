// Host test for PdpPolicy.h (DNS settle, context reuse, failed-update follow-up, status message word).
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
  CHECK(lteCtxReuseOk(true, 5, true, true));
  CHECK(lteCtxReuseOk(true, 1, true, true));
  CHECK(!lteCtxReuseOk(false, 5, true, true));
  CHECK(!lteCtxReuseOk(true, 2, true, true));
  CHECK(!lteCtxReuseOk(true, -1, true, true));
  CHECK(!lteCtxReuseOk(true, 5, false, true));
  CHECK(!lteCtxReuseOk(true, 5, true, false));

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

  if (fails) return 1;
  printf("ok pdp policy\n");
  return 0;
}
