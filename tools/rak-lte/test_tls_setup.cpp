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

  return gFail ? 1 : 0;
}
