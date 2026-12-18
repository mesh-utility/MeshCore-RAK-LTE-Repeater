#include "ModemPolicy.h"

#include <cstdio>
#include <cstring>

static int gFail = 0;

static void expect(const char* name, bool ok) {
  if (ok) {
    std::printf("PASS %s\n", name);
    return;
  }
  std::printf("FAIL %s\n", name);
  gFail++;
}

int main() {
  expect("session stays", modemNextAfterSession() == MODEM_NEXT_STAY);
  expect("abort stays", modemNextAfterAbort() == MODEM_NEXT_STAY);
  expect("idle stays", modemNextAfterIdle() == MODEM_NEXT_STAY);
  expect("no at recovers", modemNextAfterNoAt(0) == MODEM_NEXT_RECOVER);
  expect("no at after cycle waits", modemNextAfterNoAt(1) == MODEM_NEXT_STAY);
  expect("retry is 60s", MODEM_POWER_RETRY_MS == 60000u);

  expect("low batt no block", lteBatteryBlocksSession(3000, 3400) == 0);
  expect("zero batt no block", lteBatteryBlocksSession(0, 3400) == 0);
  expect("high batt no block", lteBatteryBlocksSession(4200, 3900) == 0);
  expect("mode off keeps modem", lteModeOffPowersModem() == 0);

  expect("registered home",
         modemReportState(0, 1, MODEM_CPIN_READY, 1, 0, 0) == MODEM_REPORT_REGISTERED);
  expect("registered roam",
         modemReportState(0, 1, MODEM_CPIN_READY, 5, 0, 0) == MODEM_REPORT_REGISTERED);
  expect("searching cereg 2",
         modemReportState(0, 1, MODEM_CPIN_READY, 2, 0, 0) == MODEM_REPORT_SEARCHING);
  expect("searching unknown",
         modemReportState(0, 1, MODEM_CPIN_NONE, -1, 0, 0) == MODEM_REPORT_SEARCHING);
  expect("no sim", modemReportState(0, 1, MODEM_CPIN_MISSING, 0, 0, 0) == MODEM_REPORT_NOSIM);
  expect("pin is error", modemReportState(0, 1, MODEM_CPIN_PIN, 0, 0, 0) == MODEM_REPORT_ERROR);
  expect("puk is error", modemReportState(0, 1, MODEM_CPIN_PUK, 2, 0, 0) == MODEM_REPORT_ERROR);
  expect("denied is error", modemReportState(0, 1, MODEM_CPIN_READY, 3, 0, 0) == MODEM_REPORT_ERROR);
  expect("booting is searching",
         modemReportState(1, 0, MODEM_CPIN_NONE, -1, 0, 0) == MODEM_REPORT_SEARCHING);
  expect("pulse is searching",
         modemReportState(0, 0, MODEM_CPIN_READY, 1, 0, 0) == MODEM_REPORT_SEARCHING);
  expect("recover fail is error",
         modemReportState(1, 0, MODEM_CPIN_NONE, -1, 1, 0) == MODEM_REPORT_ERROR);
  expect("off only if abandoned",
         modemReportState(1, 0, MODEM_CPIN_NONE, -1, 0, 1) == MODEM_REPORT_OFF);
  expect("fault does not say off",
         modemReportState(1, 0, MODEM_CPIN_NONE, -1, 1, 1) == MODEM_REPORT_ERROR);
  expect("stale cereg dropped on fault", modemReportCereg(0, -1, 1, 1) == -1);
  expect("fresh cereg kept", modemReportCereg(1, 2, 1, 1) == 2);
  expect("snap cereg when healthy", modemReportCereg(0, -1, 1, 0) == 1);
  int stale = modemReportCereg(0, -1, 1, 1);
  expect("dead at is error not registered",
         modemReportState(0, 1, MODEM_CPIN_READY, stale, 1, 0) == MODEM_REPORT_ERROR);
  expect("words", std::strcmp(modemReportWord(MODEM_REPORT_REGISTERED), "Registered") == 0 &&
                      std::strcmp(modemReportWord(MODEM_REPORT_SEARCHING), "Searching") == 0 &&
                      std::strcmp(modemReportWord(MODEM_REPORT_NOSIM), "No SIM") == 0 &&
                      std::strcmp(modemReportWord(MODEM_REPORT_ERROR), "Error") == 0 &&
                      std::strcmp(modemReportWord(MODEM_REPORT_OFF), "Off") == 0);

  expect("codes skip old on/running",
         MODEM_REPORT_OFF == 0 && MODEM_REPORT_REGISTERED == 3 && MODEM_REPORT_SEARCHING == 4 &&
             MODEM_REPORT_NOSIM == 5 && MODEM_REPORT_ERROR == 6);

#if FORK_POWER_SAVING
  expect("power line fork", std::strcmp(ltePowerLine(), "power: fork power saving") == 0);
#else
  expect("power line stock", std::strcmp(ltePowerLine(), "power: stock (modem always on)") == 0);
#endif
#if FORK_MODEM_LIGHT_SLEEP
  expect("qsclk sent", modemLightSleepAt() && std::strcmp(modemLightSleepAt(), "AT+QSCLK=1") == 0);
#else
  expect("qsclk not sent", modemLightSleepAt() == nullptr);
#endif

  char line[160];
  std::snprintf(line, sizeof(line), "mode=periodic modem=Registered");
  int n = lteStatusAddPower(line, sizeof(line));
  expect("status power fits", n > 0 && std::strstr(line, ltePowerLine()) != nullptr);
  char full[32];
  std::memset(full, 'a', sizeof(full));
  full[sizeof(full) - 1] = 0;
  int n2 = lteStatusAddPower(full, sizeof(full));
  expect("status power no room", n2 == (int)std::strlen(full) && std::strchr(full, ' ') == nullptr);

  expect("backoff start", lteNextBackoffMs(86400u, 0) == 300000u);
  expect("backoff doubles", lteNextBackoffMs(86400u, 1) == 600000u && lteNextBackoffMs(86400u, 2) == 1200000u &&
                               lteNextBackoffMs(86400u, 3) == 2400000u);
  expect("backoff caps at 1h", lteNextBackoffMs(86400u, 4) == 3600000u && lteNextBackoffMs(86400u, 9) == 3600000u);
  expect("short interval clamps", lteNextBackoffMs(60u, 0) == 60000u);
  expect("enroll fail stays 1h", lteEnrollFailWaitMs(86400u) == 3600000u && lteEnrollFailWaitMs(60u) == 3600000u);

  // Registration poll: CEREG 3 is transient until the deadline.
  expect("reg 5 ok", lteRegPollVerdict(5, 1000u, 165000u) == LTE_REG_OK);
  expect("reg 1 ok", lteRegPollVerdict(1, 1000u, 165000u) == LTE_REG_OK);
  expect("reg 3 keeps waiting", lteRegPollVerdict(3, 2000u, 165000u) == LTE_REG_WAIT);
  expect("reg 3 then 5 ok", lteRegPollVerdict(3, 2000u, 165000u) == LTE_REG_WAIT &&
                               lteRegPollVerdict(5, 4000u, 165000u) == LTE_REG_OK);
  expect("reg 2 keeps waiting", lteRegPollVerdict(2, 60000u, 165000u) == LTE_REG_WAIT);
  expect("reg 3 at deadline denied", lteRegPollVerdict(3, 165001u, 165000u) == LTE_REG_FAIL_DENIED);
  expect("reg 2 at deadline none", lteRegPollVerdict(2, 165001u, 165000u) == LTE_REG_FAIL_NONE);
  expect("reg 5 at deadline ok", lteRegPollVerdict(5, 170000u, 165000u) == LTE_REG_OK);
  // Boot GPS after the boot check-in.
  expect("boot gps after ok", lteBootGpsAfterCheckin(true, 0));
  expect("boot gps waits after 1 fail", !lteBootGpsAfterCheckin(false, 1));
  expect("boot gps waits after 2 fails", !lteBootGpsAfterCheckin(false, 2));
  expect("boot gps after 3 fails", lteBootGpsAfterCheckin(false, 3));
  // User check-in stops only an automatic GPS run.
  expect("checkin stops auto gps", lteCheckinStopsGps(true, true));
  expect("checkin keeps user gps", !lteCheckinStopsGps(true, false));
  expect("checkin no gps", !lteCheckinStopsGps(false, false));

  {
    char b[48];
    lteHttpFailText(b, sizeof(b), "status post failed", "http404");
    expect("fail text http code", std::strcmp(b, "status post failed http404") == 0);
    lteHttpFailText(b, sizeof(b), "status post failed", "");
    expect("fail text no cause", std::strcmp(b, "status post failed") == 0);
    lteHttpFailText(b, sizeof(b), "enroll http", "url connect failed");
    expect("fail text connect", std::strcmp(b, "enroll http url connect failed") == 0);
  }

  {
    char a[20], b[20];
    int n = lteParseContRdpDns("\r\n+CGCONTRDP: 1,5,\"hologram\",10.1.2.3,,8.8.4.4,208.67.222.222\r\nOK\r\n", a, sizeof(a), b, sizeof(b));
    expect("dns parse 2", n == 2 && std::strcmp(a, "8.8.4.4") == 0 && std::strcmp(b, "208.67.222.222") == 0);
    n = lteParseContRdpDns("+CGCONTRDP: 1,5,\"x\",10.1.2.3.255.255.255.0,10.1.2.1,172.16.0.1,0.0.0.0\r\n", a, sizeof(a), b, sizeof(b));
    expect("dns parse skips 0.0.0.0", n == 1 && std::strcmp(a, "172.16.0.1") == 0 && b[0] == 0);
    n = lteParseContRdpDns("ERROR", a, sizeof(a), b, sizeof(b));
    expect("dns parse none", n == 0 && a[0] == 0 && b[0] == 0);
  }

  // QCFG read-back: write only when the saved value differs (a write with effect 1 searches the network).
  expect("qcfg scanseq same", lteQcfgIs("\r\n+QCFG: \"nwscanseq\",0203\r\n\r\nOK\r\n", "nwscanseq", "0203"));
  expect("qcfg scanseq 3-rat same", lteQcfgIs("+QCFG: \"nwscanseq\",020300\r\nOK", "nwscanseq", "0203"));
  expect("qcfg scanseq differs", !lteQcfgIs("+QCFG: \"nwscanseq\",0302\r\nOK", "nwscanseq", "0203"));
  expect("qcfg scanseq auto differs", !lteQcfgIs("+QCFG: \"nwscanseq\",00\r\nOK", "nwscanseq", "0203"));
  expect("qcfg iotop same", lteQcfgIs("+QCFG: \"iotopmode\",0\r\nOK", "iotopmode", "0"));
  expect("qcfg iotop differs", !lteQcfgIs("+QCFG: \"iotopmode\",2\r\nOK", "iotopmode", "0"));
  expect("qcfg error", !lteQcfgIs("ERROR", "iotopmode", "0"));
  expect("qcfg other key", !lteQcfgIs("+QCFG: \"band\",0,0\r\nOK", "iotopmode", "0"));
  expect("qcfg null", !lteQcfgIs(nullptr, "iotopmode", "0"));
  // BG77 reply after a write of 0203: it appends the RAT the write left out (01).
  expect("qcfg scanseq bg77 fill-in same", lteQcfgIs("\r\n+QCFG: \"nwscanseq\",020301\r\n\r\nOK\r\n", "nwscanseq", "0203"));
  expect("qcfg scanseq fill-in 00 tail same", lteQcfgIs("+QCFG: \"nwscanseq\",02030100\r\nOK", "nwscanseq", "0203"));
  expect("qcfg scanseq other order differs", !lteQcfgIs("+QCFG: \"nwscanseq\",030201\r\nOK", "nwscanseq", "0203"));
  expect("qcfg scanseq gsm first differs", !lteQcfgIs("+QCFG: \"nwscanseq\",010203\r\nOK", "nwscanseq", "0203"));
  expect("qcfg scanseq repeat differs", !lteQcfgIs("+QCFG: \"nwscanseq\",020302\r\nOK", "nwscanseq", "0203"));
  expect("qcfg scanseq odd tail differs", !lteQcfgIs("+QCFG: \"nwscanseq\",02030\r\nOK", "nwscanseq", "0203"));
  expect("qcfg scanseq short differs", !lteQcfgIs("+QCFG: \"nwscanseq\",02\r\nOK", "nwscanseq", "0203"));
  expect("qcfg iotop 0 vs 01 differs", !lteQcfgIs("+QCFG: \"iotopmode\",01\r\nOK", "iotopmode", "0"));

  // Enroll phase is not terminal (beta.1 bug: phase 5 >= 4 ended the job before the enroll POST).
  expect("http enroll first", lteHttpFirstPhase(1) == LTE_HTTP_ENROLL);
  expect("http no enroll first", lteHttpFirstPhase(0) == LTE_HTTP_DEFERRED);
  expect("http enroll not done", !lteHttpPhaseDone(LTE_HTTP_ENROLL));
  expect("http only 4 done", lteHttpPhaseDone(4) && !lteHttpPhaseDone(0) && !lteHttpPhaseDone(1) &&
                                 !lteHttpPhaseDone(2) && !lteHttpPhaseDone(3));
  expect("http after enroll ok", lteHttpPhaseAfterEnrollOk() == LTE_HTTP_DEFERRED &&
                                     !lteHttpPhaseDone(lteHttpPhaseAfterEnrollOk()));
  {
    // Walk an enrolling session the way the driver does: enroll, then 0..3, then done.
    int ph = lteHttpFirstPhase(1);
    int posts = 0;
    int steps = 0;
    bool enrolled = false;
    while (!lteHttpPhaseDone(ph) && steps < 20) {
      steps++;
      if (ph == LTE_HTTP_ENROLL) { posts++; enrolled = true; ph = lteHttpPhaseAfterEnrollOk(); }
      else ph++;
    }
    expect("http enroll walk posts enroll", enrolled && posts == 1);
    expect("http enroll walk reaches done", ph == LTE_HTTP_DONE && steps == 5);
  }

  if (gFail) {
    std::printf("FAIL test_modem_policy %d\n", gFail);
    return 1;
  }
  std::printf("PASS test_modem_policy\n");
  return 0;
}
