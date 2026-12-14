// Host checks for SIM bring-up parsing and the retry decision.
// Compiles SimDetect.cpp. No modem, no Arduino.

#include "SimDetect.h"

#include <stdio.h>
#include <string.h>

static int gFail = 0;

static void expect(const char* name, bool ok) {
  if (ok) {
    printf("PASS %s\n", name);
    return;
  }
  printf("FAIL %s\n", name);
  gFail++;
}

static bool kindIs(const char* text, SimCpinKind kind, int cme) {
  SimCpinParse p = simParseCpin(text);
  return p.kind == kind && p.cme == cme;
}

static bool linesFit(const char* s) {
  if (!s) return false;
  int nlines = 0;
  while (*s) {
    const char* nl = strchr(s, '\n');
    size_t n = nl ? (size_t)(nl - s) : strlen(s);
    if (n == 0 || n >= 160) return false;
    nlines++;
    if (!nl) break;
    s = nl + 1;
  }
  return nlines >= 1;
}

int main() {
  expect("cpin ready", kindIs("+CPIN: READY", SIM_CPIN_READY, -1));
  expect("cpin ready crlf", kindIs("\r\n+CPIN: READY\r\n", SIM_CPIN_READY, -1));
  expect("cpin sim pin", kindIs("+CPIN: SIM PIN", SIM_CPIN_PIN, -1));
  expect("cpin sim puk", kindIs("+CPIN: SIM PUK", SIM_CPIN_PUK, -1));
  expect("cpin pin2", kindIs("+CPIN: SIM PIN2", SIM_CPIN_PIN, -1));
  expect("cpin puk2", kindIs("+CPIN: SIM PUK2", SIM_CPIN_PUK, -1));
  expect("cpin not ready", kindIs("+CPIN: NOT READY", SIM_CPIN_RETRY, -1));
  expect("not ready is not ready word", simParseCpin("+CPIN: NOT READY").kind != SIM_CPIN_READY);
  expect("cpin not inserted", kindIs("+CPIN: NOT INSERTED", SIM_CPIN_MISSING, -1));
  expect("cme 10 captured", kindIs("\r\n+CME ERROR: 10\r\n", SIM_CPIN_MISSING, 10));
  expect("cme verbose not inserted",
         kindIs("+CME ERROR: SIM not inserted", SIM_CPIN_MISSING, -1));
  expect("cme 13", kindIs("+CME ERROR: 13", SIM_CPIN_RETRY, 13));
  expect("cme 14", kindIs("+CME ERROR: 14", SIM_CPIN_RETRY, 14));
  expect("cme 11 pin", kindIs("+CME ERROR: 11", SIM_CPIN_PIN, 11));
  expect("cme 12 puk", kindIs("+CME ERROR: 12", SIM_CPIN_PUK, 12));
  expect("bare error", kindIs("ERROR", SIM_CPIN_ERROR, -1));
  expect("empty retries", kindIs("", SIM_CPIN_RETRY, -1));
  expect("null is error", simParseCpin(nullptr).kind == SIM_CPIN_ERROR);

  expect("again missing at 0", simCpinAgain(SIM_CPIN_MISSING, 0));
  expect("again missing inside", simCpinAgain(SIM_CPIN_MISSING, 19999));
  expect("again missing at budget", !simCpinAgain(SIM_CPIN_MISSING, 20000));
  expect("again retry inside", simCpinAgain(SIM_CPIN_RETRY, 0));
  expect("again error inside", simCpinAgain(SIM_CPIN_ERROR, 1500));
  expect("ready not retried", !simCpinAgain(SIM_CPIN_READY, 0));
  expect("pin not retried", !simCpinAgain(SIM_CPIN_PIN, 0));
  expect("puk not retried", !simCpinAgain(SIM_CPIN_PUK, 0));

  int a = -1, b = -1;
  expect("qsimstat 0,1", simParseQsimstat("+QSIMSTAT: 0,1", &a, &b) && a == 0 && b == 1);
  expect("qsimstat 1,0", simParseQsimstat("+QSIMSTAT: 1,0", &a, &b) && a == 1 && b == 0);
  expect("qsimstat 1,2", simParseQsimstat("\r\n+QSIMSTAT: 1,2\r\nOK", &a, &b) && a == 1 && b == 2);
  expect("qsimstat junk", !simParseQsimstat("OK", &a, &b));
  expect("qsimdet 1,0", simParseQsimdet("+QSIMDET: 1,0", &a, &b) && a == 1 && b == 0);
  expect("qsimdet 0,0", simParseQsimdet("+QSIMDET: 0,0", &a, &b) && a == 0 && b == 0);
  expect("qsimdet 0,1", simParseQsimdet("+QSIMDET: 0,1", &a, &b) && a == 0 && b == 1);
  int q = -1;
  expect("qinistat 0", simParseQinistat("+QINISTAT: 0", &q) && q == 0);
  expect("qinistat 1", simParseQinistat("+QINISTAT: 1", &q) && q == 1);
  expect("qinistat 3", simParseQinistat("+QINISTAT: 3", &q) && q == 3);
  expect("qinistat junk", !simParseQinistat("OK", &q));

  char last4[5];
  expect("qccid manual",
         simIccidLast4("+QCCID: 89860025128306012474", last4) && strcmp(last4, "2474") == 0);
  expect("qccid trailing f",
         simIccidLast4("+QCCID: 89014103211118510720F", last4) && strcmp(last4, "0720") == 0);
  expect("qccid short", !simIccidLast4("+QCCID: 123", last4));

  SimDetMode mode = SIMDET_ON;
  expect("det auto", simDetParse("auto", &mode) && mode == SIMDET_AUTO &&
                         strcmp(simDetName(mode), "auto") == 0);
  expect("det on", simDetParse("on", &mode) && mode == SIMDET_ON && strcmp(simDetName(mode), "on") == 0);
  expect("det off", simDetParse("off", &mode) && mode == SIMDET_OFF &&
                        strcmp(simDetName(mode), "off") == 0);
  expect("det junk", !simDetParse("maybe", &mode) && mode == SIMDET_OFF);
  expect("det null", !simDetParse(nullptr, &mode));

  expect("clear auto missing det1",
         simShouldClearDet(SIMDET_AUTO, SIM_CPIN_MISSING, 1, 0));
  expect("clear auto det0", !simShouldClearDet(SIMDET_AUTO, SIM_CPIN_MISSING, 0, 0));
  expect("clear auto det unknown", !simShouldClearDet(SIMDET_AUTO, SIM_CPIN_MISSING, -1, 0));
  expect("clear auto ready", !simShouldClearDet(SIMDET_AUTO, SIM_CPIN_READY, 1, 0));
  expect("clear already tried", !simShouldClearDet(SIMDET_AUTO, SIM_CPIN_MISSING, 1, 1));
  expect("clear on never", !simShouldClearDet(SIMDET_ON, SIM_CPIN_MISSING, 1, 0));
  expect("clear off ready", simShouldClearDet(SIMDET_OFF, SIM_CPIN_READY, 1, 0));
  expect("clear off none", simShouldClearDet(SIMDET_OFF, SIM_CPIN_NONE, 1, 0));
  expect("clear off det0", !simShouldClearDet(SIMDET_OFF, SIM_CPIN_NONE, 0, 0));

  expect("fast 0", simFastDelayMs(0) == 30000u);
  expect("fast 1", simFastDelayMs(1) == 60000u);
  expect("fast 2", simFastDelayMs(2) == 120000u);
  expect("fast 3", simFastDelayMs(3) == 300000u);
  expect("fast 10", simFastDelayMs(10) == 300000u);
  expect("retry inside hour", simRetryDelayMs(1, 1000u, 0, 999u) == 30000u);
  expect("retry just inside", simRetryDelayMs(1, 3599999u, 1, 999u) == 60000u);
  expect("retry at hour", simRetryDelayMs(1, 3600000u, 0, 999u) == 999u);
  expect("retry not fast", simRetryDelayMs(0, 0, 0, 43200000u) == 43200000u);
  expect("reason missing", simReasonIsFast("sim missing") == 1);
  expect("reason not ready", simReasonIsFast("sim not ready") == 1);
  expect("reason pin", simReasonIsFast("sim pin") == 1);
  expect("reason puk", simReasonIsFast("sim puk") == 1);
  expect("reason other", simReasonIsFast("bringup at") == 0 && simReasonIsFast(nullptr) == 0);
  expect("fail words", strcmp(simFailReason(SIM_CPIN_PIN), "sim pin") == 0 &&
                          strcmp(simFailReason(SIM_CPIN_PUK), "sim puk") == 0 &&
                          strcmp(simFailReason(SIM_CPIN_MISSING), "sim missing") == 0 &&
                          strcmp(simFailReason(SIM_CPIN_RETRY), "sim not ready") == 0);
  expect("hold young", simHoldPower(1, 0) == 0);
  expect("hold old", simHoldPower(1, 3600000u) == 0);
  expect("hold not fast", simHoldPower(0, 0) == 0);

  char hint[180];
  int hn = simMissingUserLine(10, hint, sizeof(hint));
  expect("user line cme", hn > 0 && hn < 160 && strstr(hint, "reseat") != nullptr &&
                             strstr(hint, "RAK5860") != nullptr && strstr(hint, "CME 10") != nullptr &&
                             strstr(hint, "expected tonight") == nullptr);
  hn = simMissingUserLine(-1, hint, sizeof(hint));
  expect("user line no cme", hn > 0 && hn < 160 && strstr(hint, "CME") == nullptr &&
                                strstr(hint, "reseat") != nullptr);
  expect("user line tiny", simMissingUserLine(10, hint, 8) < 0);

  SimSnap snap;
  simSnapInit(&snap);
  expect("snap init", strcmp(snap.state, "unknown") == 0 && snap.cme == -1 && snap.qini == -1 &&
                          snap.cereg == -1 && strcmp(simSnapShort(&snap), "unk") == 0);
  SimCpinParse pin = simParseCpin("+CPIN: SIM PIN");
  simSnapSetCpin(&snap, &pin);
  expect("snap pin", strcmp(snap.state, "pin") == 0 && strcmp(simSnapShort(&snap), "pin") == 0);
  SimCpinParse miss = simParseCpin("\r\n+CME ERROR: 10\r\n");
  simSnapSetCpin(&snap, &miss);
  expect("snap miss", strcmp(snap.state, "not inserted") == 0 && snap.cme == 10 &&
                          strcmp(simSnapShort(&snap), "miss") == 0);
  SimCpinParse nry = simParseCpin("+CPIN: NOT READY");
  simSnapSetCpin(&snap, &nry);
  expect("snap nry", strcmp(snap.state, "not ready") == 0 && strcmp(simSnapShort(&snap), "nry") == 0);

  simSnapInit(&snap);
  memcpy(snap.state, "not inserted", 13);
  snap.cme = 10;
  memcpy(snap.iccid4, "2474", 5);
  snap.cereg = 5;
  snap.csq = 12;
  snap.haveRf = 1;
  snap.rsrp = -110;
  snap.rsrq = -14;
  memcpy(snap.op, "hologram-operator-name!", 23);
  snap.statEn = 1;
  snap.statIns = 0;
  snap.detEn = 1;
  snap.detLvl = 0;
  snap.qini = 0;
  char lines[280];
  int ln = simFormatLines(&snap, lines, sizeof(lines));
  expect("format lines", ln > 0 && linesFit(lines) && strstr(lines, "sim=not inserted") != nullptr &&
                            strstr(lines, "cme=10") != nullptr && strstr(lines, "iccid=2474") != nullptr &&
                            strstr(lines, "reg=5") != nullptr && strstr(lines, "rsrp=-110") != nullptr &&
                            strstr(lines, "qsimdet=1,0") != nullptr && strstr(lines, "qini=0") != nullptr);
  expect("format tiny", simFormatLines(&snap, lines, 8) < 0);

  char msg[400];
  int mn = simFormatMsg(msg, sizeof(msg), "1.0.0-beta.1-extra-long-version",
                        "sim not ready and then some more text", &snap);
  expect("format msg cap", mn > 0 && mn <= 179 && (int)strlen(msg) == mn &&
                              strstr(msg, "sim=not inserted") != nullptr &&
                              strstr(msg, "iccid=2474") != nullptr);

  expect("cme 13 retryable", simCmeRetryable(13) && simCmeRetryable(14) && !simCmeRetryable(10) &&
                                 !simCmeRetryable(-1));
  expect("cmd retry budget", simCmdRetry(13, 0) && simCmdRetry(14, 2) && !simCmdRetry(13, 3) &&
                                 !simCmdRetry(10, 0));
  expect("qini bit0", simQiniCpinReady(1) && simQiniCpinReady(3) && !simQiniCpinReady(0) &&
                          !simQiniCpinReady(2) && !simQiniCpinReady(-1));

  SimCpinParse c13 = simParseCpin("+CME ERROR: 13");
  SimCpinParse c10 = simParseCpin("+CME ERROR: 10");
  SimCpinParse cpin = simParseCpin("+CPIN: READY");
  SimCpinParse pinLock = simParseCpin("+CPIN: SIM PIN");
  expect("gate wait cme13", simGateAct(&c13, -1, 0) == SIM_GATE_WAIT);
  expect("gate wait inside", simGateAct(&c13, -1, 19999) == SIM_GATE_WAIT);
  expect("gate budget cme13", simGateAct(&c13, -1, 20000) == SIM_GATE_NOT_READY);
  expect("gate qini ready", simGateAct(&c13, 1, 0) == SIM_GATE_READY);
  expect("gate pin wins qini", simGateAct(&pinLock, 3, 0) == SIM_GATE_PIN);
  expect("gate cme10 wait", simGateAct(&c10, -1, 1500) == SIM_GATE_WAIT);
  expect("gate cme10 budget", simGateAct(&c10, -1, 20000) == SIM_GATE_MISSING);
  expect("gate ready", simGateAct(&cpin, -1, 0) == SIM_GATE_READY);

  char note[32];
  expect("iccid note", simIccidFailNote(13, note, sizeof(note)) > 0 && strcmp(note, "iccid: cme 13") == 0);

  SimTrack tr;
  simTrackInit(&tr);
  simTrackOnCpin(&tr, &cpin, 1000);
  simTrackOnIccid(&tr, "89014103211118516847", 1000);
  simTrackOnCpin(&tr, &c13, 1000 + 360000);
  char flap[80];
  int fl = simTrackFlapLine(&tr, 1000 + 360000, flap, sizeof(flap));
  expect("flap line", fl > 0 && fl < 80 && strcmp(flap, "SIM unstable: ready 6 min ago, then CME 13") == 0);
  expect("flap hint", strcmp(simTrackHint(), "reseat the SIM or try another card") == 0);
  expect("fail once", tr.failCount == 1 && tr.flap == 1);
  simTrackOnCpin(&tr, &c13, 1000 + 360000 + 1500);
  expect("retry same episode", tr.failCount == 1);
  expect("iccid kept", strcmp(tr.iccid, "89014103211118516847") == 0 && tr.iccidMs == 1000);
  simTrackNoteCme(&tr, 14, 1000 + 360000 + 3000);
  expect("cme14 same episode", tr.failCount == 1 && tr.cme == 14);
  simTrackOnCpin(&tr, &cpin, 1000 + 400000);
  expect("ready clears flap", tr.flap == 0 && tr.failCount == 1 && tr.lastReadyMs == 1000 + 400000);
  SimCpinParse c14 = simParseCpin("+CME ERROR: 14");
  simTrackOnCpin(&tr, &c14, 1000 + 400000 + 5000);
  expect("new episode", tr.failCount == 2 && tr.flap == 1);
  char flap2[80];
  simTrackFlapLine(&tr, 1000 + 400000 + 5000, flap2, sizeof(flap2));
  expect("flap seconds", strstr(flap2, "ready 5 s ago") != nullptr && strstr(flap2, "CME 14") != nullptr);

  char suf[48];
  int sn = simStatusSuffix(&tr, 1000 + 400000 + 5000, suf, sizeof(suf));
  expect("suffix short", sn > 0 && sn < 40 && strstr(suf, "ago=") != nullptr && strstr(suf, "sf=2") != nullptr &&
                            strstr(suf, "flap=14") != nullptr);

  char joined[180];
  const char* base =
      "mode=periodic int=604800 cfg=enr modem=off run=- enroll=none last=none fails=0 next=100 csq=99 sim=rdy "
      "cme=14 icc=6847 reg=5";
  int jn = simStatusJoin(base, &tr, 1000 + 400000 + 5000, joined, 160);
  expect("status fits", jn > 0 && jn <= 159 && (int)strlen(joined) == jn && strstr(joined, "sf=2") != nullptr);

  char longBase[180];
  memset(longBase, 'x', 150);
  longBase[150] = 0;
  int j2 = simStatusJoin(longBase, &tr, 1000, joined, 160);
  expect("status no partial", j2 == 150 && strcmp(joined, longBase) == 0);

  char msg2[400];
  int m2 = simFormatMsgTrack(msg2, sizeof(msg2), "1.0.0-beta.1", "ok", &snap, &tr, 1000 + 400000 + 5000);
  expect("msg track cap", m2 > 0 && m2 <= 179 && (int)strlen(msg2) == m2);
  int m3 = simFormatMsgTrack(msg2, sizeof(msg2), "1.0.0-beta.1-extra-long-version",
                             "sim not ready and then some more text", &snap, &tr, 1000);
  expect("msg track still capped", m3 > 0 && m3 <= 179 && (int)strlen(msg2) == m3);

  expect("reset wait", modemResetDecide(0, 0, 29999, 0) == 0);
  expect("reset cycle", modemResetDecide(0, 0, 30000, 0) == 2);
  expect("reset rdy", modemResetDecide(1, 0, 1000, 0) == 1);
  expect("reset at", modemResetDecide(0, 1, 5000, 0) == 1);
  expect("reset give up", modemResetDecide(0, 0, 30000, 1) == 3);
  expect("reset late rdy", modemResetDecide(1, 0, 40000, 1) == 1);
  expect("off gap first", modemOffWaitMs(0, 5000) == 0);
  expect("off gap full", modemOffWaitMs(1000, 1000) == 3000);
  expect("off gap left", modemOffWaitMs(1000, 3999) == 1);
  expect("off gap done", modemOffWaitMs(1000, 4000) == 0);

  char idle[96];
  int il = lteIdleOffLine(600, idle, sizeof(idle));
  expect("idle line", il > 0 && il < 96 &&
                          strcmp(idle, "modem stays on: idle timeout 600 s; AT session ended") == 0);
  expect("sim failure fast", simReasonIsFast("sim failure") == 1 && simReasonIsFast("no ip") == 0);

  if (gFail) {
    printf("FAIL test_sim_detect %d\n", gFail);
    return 1;
  }
  printf("PASS test_sim_detect\n");
  return 0;
}
