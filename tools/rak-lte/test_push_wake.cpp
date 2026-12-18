#include "PushWake.h"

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
  PushUrcScan sc;
  PushDecide d;

  pushScanUrc("+QIURC: \"recv\",11,1,\"10.0.0.1\",4010\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("direct recv wakes", d.wake == 1 && d.recvLen == 1 && d.reopen == 0 && d.up == 0);
  expect("direct recv length", pushRecvDataLen("+QIURC: \"recv\",11,1,\"10.0.0.1\",4010") == 1);
  expect("no qird for direct", pushNeedsQird(&sc) == 0);

  pushScanUrc("+QIURC: \"recv\",11\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("buffer recv wakes", d.wake == 1 && d.recvLen < 0);
  expect("buffer needs qird", pushNeedsQird(&sc) == 1);
  expect("buffer length is 0", pushRecvDataLen("+QIURC: \"recv\",11") == 0);

  pushScanUrc("+QIURC: \"recv\",2,4\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("other socket ignored", d.wake == 0);

  pushScanUrc("+QIURC: \"closed\",11\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("closed reopens", d.reopen == 1 && d.wake == 0 && d.up == 0);

  pushScanUrc("+QIURC: \"closed\",3\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("other close ignored", d.reopen == 0);

  pushScanUrc("+QIURC: \"pdpdeact\",1\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("pdpdeact reopens", d.reopen == 1 && d.up == 0);

  pushScanUrc("+QIOPEN: 11,0\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("open err 0 is up", d.up == 1 && d.reopen == 0 && sc.openErr == 0);

  pushScanUrc("+QIOPEN: 11,563\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("open err reopens", d.up == 0 && d.reopen == 1 && sc.openErr == 563);

  pushScanUrc("+QIOPEN: 11,0\n+QIURC: \"closed\",11\n", PUSH_CONN_ID, &sc);
  pushDecide(&sc, &d);
  expect("close wins over open", d.up == 1 && d.reopen == 1);

  char cmd[80];
  expect("open cmd", pushOpenCmd(cmd, sizeof(cmd), 4010) > 0 &&
                         std::strcmp(cmd, "AT+QIOPEN=1,11,\"UDP SERVICE\",\"127.0.0.1\",0,4010,1") == 0);
  expect("bad port coerced", pushOpenCmd(cmd, sizeof(cmd), 1) > 0 && std::strstr(cmd, ",4010,1") != nullptr);
  expect("close cmd", pushCloseCmd(cmd, sizeof(cmd)) > 0 && std::strcmp(cmd, "AT+QICLOSE=11") == 0);
  expect("qird cmd", pushQirdCmd(cmd, sizeof(cmd)) > 0 && std::strcmp(cmd, "AT+QIRD=11,1500") == 0);

  int stat = -1;
  expect("cereg urc", pushCeregStat("+CEREG: 1\n", &stat) == 1 && stat == 1);
  expect("cereg query", pushCeregStat("+CEREG: 2,5\n", &stat) == 1 && stat == 5);
  expect("cereg last wins", pushCeregStat("+CEREG: 1\n+CEREG: 2,0\n", &stat) == 1 && stat == 0);
  expect("cereg missing", pushCeregStat("OK\n", &stat) == 0);

  char field[32];
  expect("status up", pushStatusField(field, sizeof(field), 1, 4010) > 0 &&
                          std::strcmp(field, "udp:4010,up") == 0);
  expect("status down is off", pushStatusField(field, sizeof(field), 0, 4010) > 0 &&
                                   std::strcmp(field, "off") == 0);
  char line[40];
  std::strcpy(line, "mode=periodic");
  int n = pushStatusAppend(line, sizeof(line), 1, 4010);
  expect("status append", n > 0 && std::strstr(line, " push=udp:4010,up") != nullptr);
  char tight[8];
  std::strcpy(tight, "abcdef");
  int kept = pushStatusAppend(tight, sizeof(tight), 1, 4010);
  expect("status no room", kept == 6 && std::strcmp(tight, "abcdef") == 0);

  int on = 0;
  uint16_t port = 0;
  expect("parse on", pushParseOn("on", &on) && on == 1 && pushParseOn("off", &on) && on == 0);
  expect("parse on junk", !pushParseOn("yes", &on));
  expect("parse port", pushParsePort("4010", &port) && port == 4010);
  expect("parse port low", !pushParsePort("1023", &port));
  expect("parse port junk", !pushParsePort("4010x", &port));

  PushLimit lim;
  std::memset(&lim, 0, sizeof(lim));
  expect("first admit", pushAdmit(&lim, 1000, PUSH_MIN_GAP_MS, PUSH_MAX_PER_HOUR) == 1);
  uint32_t last = lim.lastMs;
  uint16_t count = lim.count;
  expect("gap drop", pushAdmit(&lim, 1000 + 14000, PUSH_MIN_GAP_MS, PUSH_MAX_PER_HOUR) == 0);
  expect("drop does not move", lim.lastMs == last && lim.count == count);
  expect("gap ok", pushAdmit(&lim, 1000 + 15000, PUSH_MIN_GAP_MS, PUSH_MAX_PER_HOUR) == 1);
  std::memset(&lim, 0, sizeof(lim));
  int admitted = 0;
  for (int i = 0; i < 40; i++) {
    admitted += pushAdmit(&lim, (uint32_t)(i * 20000), PUSH_MIN_GAP_MS, PUSH_MAX_PER_HOUR);
  }
  expect("hour cap", admitted == PUSH_MAX_PER_HOUR);
  expect("after hour", pushAdmit(&lim, 40u * 20000u + PUSH_HOUR_MS, PUSH_MIN_GAP_MS, PUSH_MAX_PER_HOUR) == 1);

  expect("recv cap", pushRecvDataLen("+QIURC: \"recv\",11,9000") == 1500);
  expect("not recv", pushRecvDataLen("+QIURC: \"closed\",11") == -1);

  // Check-in listener plan: report what the repeater idles with.
  expect("plan: push off does nothing", pushSessionPlan(0, 0, 0, 1, 0) == PUSH_PLAN_NONE);
  expect("plan: already up does nothing", pushSessionPlan(1, 1, 0, 1, 0) == PUSH_PLAN_NONE);
  expect("plan: down after own QIDEACT opens", pushSessionPlan(1, 0, 0, 1, 0) == PUSH_PLAN_OPEN);
  expect("plan: stale closed URC closes then opens", pushSessionPlan(1, 0, 1, 1, 0) == PUSH_PLAN_CLOSE_OPEN);
  expect("plan: one retry after a failed open", pushSessionPlan(1, 0, 1, 1, 1) == PUSH_PLAN_CLOSE_OPEN);
  expect("plan: stops after the session cap", pushSessionPlan(1, 0, 1, 1, PUSH_SESSION_TRIES) == PUSH_PLAN_NONE);
  expect("plan: not registered does nothing", pushSessionPlan(1, 0, 0, 0, 0) == PUSH_PLAN_NONE);
  expect("plan: bad tries does nothing", pushSessionPlan(1, 0, 0, 1, -1) == PUSH_PLAN_NONE);
  {
    // Check-in start rebuilds the context (QIDEACT closes UDP 4010): the check-in marks the listener
    // down and opens it again before the first request, with or without a stale closed URC. After a
    // mid-session rebuild (TLS retry) it is the same: down, open once, up, then nothing more.
    int up = 1, closeFirst = 0, tries = 0;
    up = 0;
    closeFirst = 0;  // startPdpRebuild / check-in step 5
    expect("rebuild: listener reopened before request", pushSessionPlan(1, up, closeFirst, 1, tries) == PUSH_PLAN_OPEN);
    up = 1; tries++;  // QIOPEN ok
    expect("rebuild: listener up, nothing more", pushSessionPlan(1, up, closeFirst, 1, tries) == PUSH_PLAN_NONE);
    up = 0; closeFirst = 0;  // second rebuild in the session
    expect("rebuild 2: reopened again", pushSessionPlan(1, up, closeFirst, 1, tries) == PUSH_PLAN_OPEN);
    up = 0; closeFirst = 1; tries = PUSH_SESSION_TRIES;  // opens keep failing: capped, reported off
    expect("rebuild: open cap holds", pushSessionPlan(1, up, closeFirst, 1, tries) == PUSH_PLAN_NONE);
  }
  {
    // A failed open is still reported off; a good one up.
    char f[24];
    pushScanUrc("+QIOPEN: 11,563\n", PUSH_CONN_ID, &sc);
    pushDecide(&sc, &d);
    expect("failed open is not up", d.up == 0 && d.reopen == 1);
    expect("failed open reports off", pushStatusField(f, sizeof(f), d.up, 4010) == 3 && std::strcmp(f, "off") == 0);
    pushScanUrc("OK\r\n\r\n+QIOPEN: 11,0\r\n", PUSH_CONN_ID, &sc);
    pushDecide(&sc, &d);
    expect("good open is up", d.up == 1 && d.reopen == 0);
    expect("good open reports up", pushStatusField(f, sizeof(f), d.up, 4010) > 0 && std::strcmp(f, "udp:4010,up") == 0);
    pushScanUrc("+QIOPEN: 6,0\n", PUSH_CONN_ID, &sc);
    pushDecide(&sc, &d);
    expect("tls tcp open is not the listener", d.up == 0);
  }

  if (gFail) {
    std::printf("FAIL test_push_wake %d\n", gFail);
    return 1;
  }
  std::printf("PASS test_push_wake\n");
  return 0;
}
