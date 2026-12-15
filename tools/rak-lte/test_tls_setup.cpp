// Host checks for the BG77 TLS AT sequence and the clock gate. No Arduino.
#include "TlsSetup.h"

#include <stdio.h>
#include <string.h>

static int gFail = 0;

static void expect(const char* name, int ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) gFail++;
}

static const char* row(char* base, int i, int cap) { return base + (size_t)i * (size_t)cap; }

static void driveUntil(TlsDrive* d, const char** script, int nscript) {
  int i = 0;
  for (int guard = 0; guard < 40; guard++) {
    if (!tlsDriveNext(d)) return;
    if (d->send == TLS_SEND_PEM) {
      tlsDriveResult(d, TLS_RES_OK, "+QFUPL: 1,0000\r\nOK");
      continue;
    }
    const char* resp = (i < nscript) ? script[i++] : "OK";
    TlsRes res = TLS_RES_OK;
    if (resp[0] == '!') {
      res = TLS_RES_ERR;
      resp++;
    } else if (strcmp(resp, "CONNECT") == 0) {
      res = TLS_RES_CONNECT;
    }
    if (!tlsDriveResult(d, res, resp)) return;
    if (d->wait_ms) {
      d->wait_ms = 0;
    }
  }
}

int main() {
  char rows[12][96];
  int n = tlsVerifyHappyCommands(1, &rows[0][0], 12, 96);
  const char* want[] = {
      "AT+CTZU=1",
      "AT+QLTS=2",
      "AT+QSSLCFG=\"sslversion\",1,4",
      "AT+QSSLCFG=\"ciphersuite\",1,0xFFFF",
      "AT+QSSLCFG=\"seclevel\",1,1",
      "AT+QSSLCFG=\"cacert\",1,\"UFS:cacert.pem\"",
      "AT+QSSLCFG=\"ignorelocaltime\",1,0",
      "AT+QSSLCFG=\"sni\",1,1",
  };
  int seq_ok = (n == 8);
  for (int i = 0; seq_ok && i < 8; i++) {
    if (strcmp(row(&rows[0][0], i, 96), want[i]) != 0) seq_ok = 0;
  }
  expect("verify sequence", seq_ok);

  n = tlsSslCommands(false, 1, &rows[0][0], 12, 96);
  const char* off[] = {
      "AT+QSSLCFG=\"sslversion\",1,4",
      "AT+QSSLCFG=\"ciphersuite\",1,0xFFFF",
      "AT+QSSLCFG=\"seclevel\",1,0",
      "AT+QSSLCFG=\"ignorelocaltime\",1,1",
      "AT+QSSLCFG=\"sni\",1,1",
  };
  int off_ok = (n == 5);
  for (int i = 0; off_ok && i < 5; i++) {
    if (strcmp(row(&rows[0][0], i, 96), off[i]) != 0) off_ok = 0;
  }
  expect("off sequence", off_ok);

  int year = 0;
  expect("qlts 2024", tlsParseYear("+QLTS: \"2024/06/01,00:00:00+00\"", &year) && year == 2024 && !tlsYearOk(year));
  expect("qlts 2025", tlsParseYear("+QLTS: \"2025/01/02,03:04:05\"", &year) && year == 2025 && tlsYearOk(year));
  expect("cclk 24", tlsParseYear("+CCLK: \"24/06/01,00:00:00-20\"", &year) && year == 2024 && !tlsYearOk(year));
  expect("cclk 25", tlsParseYear("+CCLK: \"25/01/01,00:00:00-20\"", &year) && year == 2025 && tlsYearOk(year));
  expect("garbage year", !tlsParseYear("OK", &year) && !tlsParseYear("", &year) && !tlsParseYear(0, &year));

  uint8_t odd[3] = {0x01, 0x02, 0x03};
  expect("xor16", tlsXor16(odd, 3) == 0x0202);

  TlsDrive d;
  tlsDriveInit(&d, true, true);
  const char* oldclk[] = {
      "OK",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+CCLK: \"24/06/01,00:00:00-20\"",
  };
  driveUntil(&d, oldclk, 5);
  expect("year under 2025 fails closed", d.failed && strcmp(d.err, "tls: no valid time") == 0);

  tlsDriveInit(&d, true, true);
  expect("ctzu", tlsDriveNext(&d) && strcmp(d.cmd, "AT+CTZU=1") == 0);
  expect("ctzu ok", tlsDriveResult(&d, TLS_RES_OK, "OK"));
  expect("qlts", tlsDriveNext(&d) && strcmp(d.cmd, "AT+QLTS=2") == 0);
  expect("qlts 2026", tlsDriveResult(&d, TLS_RES_OK, "+QLTS: \"2026/12/01,00:00:00\""));
  expect("qflst next", tlsDriveNext(&d) && strstr(d.cmd, "AT+QFLST=") != 0);

  char up[80];
  expect("upload cmd", tlsCaUploadCmd(up, sizeof(up), 5703) && strcmp(up, "AT+QFUPL=\"UFS:cacert.pem\",5703,60") == 0);
  uint32_t sz = 0;
  expect("qflst", tlsParseQflstSize("+QFLST: \"UFS:cacert.pem\",5703\r\nOK", &sz) && sz == 5703);
  expect("bundle present", tlsCaPem() && tlsCaLen() > 1000 && strstr(tlsCaPem(), "BEGIN CERTIFICATE"));
  expect("bundle matches self", tlsCaMatches((uint32_t)tlsCaLen(), tlsCaXor()));

  tlsDriveInit(&d, false, false);
  const char* none[] = {"OK", "OK", "OK", "OK", "OK", "OK"};
  driveUntil(&d, none, 6);
  expect("verify off finishes", !d.failed && d.send == TLS_SEND_DONE);

  char cclk[64];
  expect("cclk 2025-01-01", tlsCclkSetCmd(cclk, sizeof(cclk), 1735689600u) &&
                               strcmp(cclk, "AT+CCLK=\"25/01/01,00:00:00+00\"") == 0);
  expect("cclk 2026-06-15", tlsCclkSetCmd(cclk, sizeof(cclk), 1781526645u) &&
                               strcmp(cclk, "AT+CCLK=\"26/06/15,12:30:45+00\"") == 0);
  expect("cclk leap 2028", tlsCclkSetCmd(cclk, sizeof(cclk), 1835395200u) &&
                              strcmp(cclk, "AT+CCLK=\"28/02/29,00:00:00+00\"") == 0);
  expect("cclk 2099", tlsCclkSetCmd(cclk, sizeof(cclk), 4102444799u));
  expect("cclk before 2025", !tlsCclkSetCmd(cclk, sizeof(cclk), 1735689599u));
  expect("cclk 2100", !tlsCclkSetCmd(cclk, sizeof(cclk), 4102444800u));
  expect("cclk null", !tlsCclkSetCmd(nullptr, 64, 1735689600u) && !tlsCclkSetCmd(cclk, 8, 1735689600u));

  tlsDriveInit(&d, true, true);
  tlsDriveSetMeshEpoch(&d, 1735689599u);
  expect("mesh epoch rejected", d.mesh_epoch == 0);
  tlsDriveSetMeshEpoch(&d, 1735689600u);
  expect("mesh epoch stored", d.mesh_epoch == 1735689600u);

  // Valid first QLTS never writes the clock and never asks NTP.
  tlsDriveInit(&d, true, true);
  tlsDriveSetMeshEpoch(&d, 1735689600u);
  const char* goodFirst[] = {"OK", "+QLTS: \"2026/12/01,00:00:00\""};
  char seen[16][96];
  int seenN = 0;
  {
    int i = 0;
    for (int guard = 0; guard < 8 && tlsDriveNext(&d); guard++) {
      if (seenN < 16) snprintf(seen[seenN++], 96, "%s", d.cmd);
      const char* resp = (i < 2) ? goodFirst[i++] : "OK";
      if (!tlsDriveResult(&d, TLS_RES_OK, resp)) break;
      if (strstr(d.cmd, "AT+QFLST=")) break;
    }
  }
  int skipped = 1;
  for (int i = 0; i < seenN; i++) {
    if (strstr(seen[i], "AT+QNTP") || strstr(seen[i], "AT+CCLK=\"")) skipped = 0;
  }
  expect("valid first qlts skips rescue", skipped && seenN >= 2 && strstr(seen[seenN - 1], "AT+QFLST="));

  // Mesh clock is pushed, re-read succeeds, NTP is not used.
  tlsDriveInit(&d, true, true);
  tlsDriveSetMeshEpoch(&d, 1735689600u);
  const char* meshOk[] = {
      "OK",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+CCLK: \"24/06/01,00:00:00-20\"",
      "OK",
      "+QLTS: \"2026/01/02,03:04:05\"",
  };
  seenN = 0;
  int meshSet = 0;
  int meshNtp = 0;
  {
    int i = 0;
    for (int guard = 0; guard < 20 && tlsDriveNext(&d); guard++) {
      if (seenN < 16) snprintf(seen[seenN++], 96, "%s", d.cmd);
      if (strcmp(d.cmd, "AT+CCLK=\"25/01/01,00:00:00+00\"") == 0) meshSet = 1;
      if (strstr(d.cmd, "AT+QNTP")) meshNtp = 1;
      if (strstr(d.cmd, "AT+QFLST=")) break;
      const char* resp = (i < 7) ? meshOk[i++] : "OK";
      if (!tlsDriveResult(&d, TLS_RES_OK, resp)) break;
    }
  }
  expect("mesh cclk set", meshSet && !meshNtp && !d.failed && strstr(d.cmd, "AT+QFLST="));

  // Mesh re-read still bad: fail, and do not also try NTP.
  tlsDriveInit(&d, true, true);
  tlsDriveSetMeshEpoch(&d, 1735689600u);
  const char* meshBad[] = {
      "OK",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+CCLK: \"24/06/01,00:00:00-20\"",
      "!ERROR",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+CCLK: \"24/06/01,00:00:00-20\"",
  };
  driveUntil(&d, meshBad, 8);
  expect("mesh reread fails closed", d.failed && strcmp(d.err, "tls: no valid time") == 0);
  // driveUntil does not record commands. Walk the same script again for the strings.
  tlsDriveInit(&d, true, true);
  tlsDriveSetMeshEpoch(&d, 1735689600u);
  meshSet = 0;
  meshNtp = 0;
  {
    int i = 0;
    for (int guard = 0; guard < 20 && tlsDriveNext(&d); guard++) {
      if (strcmp(d.cmd, "AT+CCLK=\"25/01/01,00:00:00+00\"") == 0) meshSet = 1;
      if (strstr(d.cmd, "AT+QNTP")) meshNtp = 1;
      const char* resp = (i < 8) ? meshBad[i++] : "OK";
      TlsRes res = TLS_RES_OK;
      if (resp[0] == '!') {
        res = TLS_RES_ERR;
        resp++;
      }
      if (!tlsDriveResult(&d, res, resp)) break;
    }
  }
  expect("mesh fail skips ntp", d.failed && meshSet && !meshNtp && strcmp(d.err, "tls: no valid time") == 0);

  // No mesh clock: NTP, then a bad re-read, then the same failure.
  tlsDriveInit(&d, true, true);
  const char* ntpBad[] = {
      "OK",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+QLTS: \"2024/01/01,00:00:00\"",
      "+CCLK: \"24/06/01,00:00:00-20\"",
  };
  int sawNtp = 0;
  int ntpWait = -1;
  int bareWait = -1;
  {
    int i = 0;
    for (int guard = 0; guard < 20 && tlsDriveNext(&d); guard++) {
      if (strcmp(d.cmd, "AT+QNTP=1,\"pool.ntp.org\",123") == 0) {
        sawNtp = (strcmp(d.urc, "+QNTP") == 0 && d.at_ms == 20000);
        tlsDriveResult(&d, TLS_RES_OK, "OK");
        bareWait = d.wait_ms;
        d.wait_ms = 0;
        continue;
      }
      const char* resp = (i < 5) ? ntpBad[i++] : "+QLTS: \"2024/01/01,00:00:00\"";
      if (!tlsDriveResult(&d, TLS_RES_OK, resp)) break;
    }
  }
  expect("ntp command", sawNtp && bareWait == 20000);
  expect("ntp then no time", d.failed && strcmp(d.err, "tls: no valid time") == 0);

  // A time already in the NTP reply does not add another 20 s wait.
  tlsDriveInit(&d, true, true);
  {
    const char* pre[] = {
        "OK",
        "+QLTS: \"2024/01/01,00:00:00\"",
        "+QLTS: \"2024/01/01,00:00:00\"",
        "+QLTS: \"2024/01/01,00:00:00\"",
        "+CCLK: \"24/01/01,00:00:00+00\"",
    };
    int i = 0;
    for (int guard = 0; guard < 12 && tlsDriveNext(&d); guard++) {
      if (strcmp(d.cmd, "AT+QNTP=1,\"pool.ntp.org\",123") == 0) {
        tlsDriveResult(&d, TLS_RES_OK, "+QNTP: 0,\"2026/06/15,12:30:45+00\"");
        ntpWait = d.wait_ms;
        break;
      }
      const char* resp = (i < 5) ? pre[i++] : "OK";
      if (!tlsDriveResult(&d, TLS_RES_OK, resp)) break;
    }
  }
  expect("ntp with time waits 0", ntpWait == 0);

  tlsDriveInit(&d, true, true);
  {
    const char* pre[] = {
        "OK",
        "+QLTS: \"2024/01/01,00:00:00\"",
        "+QLTS: \"2024/01/01,00:00:00\"",
        "+QLTS: \"2024/01/01,00:00:00\"",
        "+CCLK: \"24/01/01,00:00:00+00\"",
    };
    int i = 0;
    int errWait = -1;
    for (int guard = 0; guard < 12 && tlsDriveNext(&d); guard++) {
      if (strcmp(d.cmd, "AT+QNTP=1,\"pool.ntp.org\",123") == 0) {
        tlsDriveResult(&d, TLS_RES_ERR, "ERROR");
        errWait = d.wait_ms;
        break;
      }
      const char* resp = (i < 5) ? pre[i++] : "OK";
      if (!tlsDriveResult(&d, TLS_RES_OK, resp)) break;
    }
    expect("ntp error waits 0", errWait == 0);
  }

  // Clock-only mode (the RAK check-in: TLS runs on the nRF52): the clock check runs, then done.
  // No QFLST, QFUPL, PEM or QSSLCFG.
  {
    TlsDrive c;
    tlsDriveInit(&c, true, true);
    tlsDriveClockOnly(&c);
    int cmds = 0, ssl = 0, file = 0, pem = 0;
    for (int guard = 0; guard < 20 && tlsDriveNext(&c); guard++) {
      if (c.send == TLS_SEND_PEM) pem = 1;
      if (strstr(c.cmd, "QSSLCFG")) ssl = 1;
      if (strstr(c.cmd, "AT+QF")) file = 1;
      cmds++;
      const char* resp = (strcmp(c.cmd, "AT+QLTS=2") == 0) ? "+QLTS: \"2026/01/02,03:04:05\"" : "OK";
      if (!tlsDriveResult(&c, TLS_RES_OK, resp)) break;
    }
    expect("clock only: ctzu + qlts then done", cmds == 2 && !c.failed && c.send == TLS_SEND_DONE);
    expect("clock only: no sslcfg, file or pem", !ssl && !file && !pem && !c.did_upload);

    // Bad clock still fails closed in clock-only mode (no mesh epoch: NTP rescue, then no time).
    tlsDriveInit(&c, true, true);
    tlsDriveClockOnly(&c);
    const char* bad[] = {"OK", "+QLTS: \"2024/01/01,00:00:00\"", "+QLTS: \"2024/01/01,00:00:00\"",
                         "+QLTS: \"2024/01/01,00:00:00\"", "+CCLK: \"24/06/01,00:00:00-20\"", "OK",
                         "+QLTS: \"2024/01/01,00:00:00\"", "+CCLK: \"24/06/01,00:00:00-20\""};
    driveUntil(&c, bad, 8);
    expect("clock only: bad clock fails closed", c.failed && strcmp(c.err, "tls: no valid time") == 0);

    // verify off skips the clock check and, in clock-only mode, everything else.
    tlsDriveInit(&c, false, false);
    tlsDriveClockOnly(&c);
    expect("clock only: verify off sends nothing", !tlsDriveNext(&c) && !c.failed && c.send == TLS_SEND_DONE);
  }

  return gFail ? 1 : 0;
}
