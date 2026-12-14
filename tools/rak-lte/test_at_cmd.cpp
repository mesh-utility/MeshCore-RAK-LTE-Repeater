// Host checks: the bytes queued for the modem match the typed AT string.
// Compiles AtCmd.cpp. No modem, no Arduino.

#include "AtCmd.h"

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

static bool exact(const AtUser* u, const char* s) {
  if (!u || !u->ok || !s) return false;
  size_t n = strlen(s);
  if (u->len != n) return false;
  if (memcmp(u->text, s, n) != 0) return false;
  return u->text[n] == 0;
}

int main() {
  AtUser u;
  char poison[32];
  memset(poison, '1', sizeof(poison));
  memcpy(poison, "AT+CFUN=1,1", 11);
  poison[11] = 0;
  poison[12] = ',';
  poison[13] = '1';
  atCopyTyped(poison, &u);
  expect("cfun comma exact", exact(&u, "AT+CFUN=1,1"));
  expect("cfun no third field", u.ok && strcmp(u.text, "AT+CFUN=1,1,1") != 0 && u.len == 11);

  atCopyTyped("AT+QCFG=\"nwscanseq\",0203,1", &u);
  expect("keep typed ,1", exact(&u, "AT+QCFG=\"nwscanseq\",0203,1"));

  atCopyTyped("  AT+QGPSCFG=\"outport\",\"none\"", &u);
  expect("quotes and lead space", exact(&u, "AT+QGPSCFG=\"outport\",\"none\""));

  atCopyTyped("\t AT+CFUN=1", &u);
  expect("tab lead", exact(&u, "AT+CFUN=1"));

  atCopyTyped("   ", &u);
  expect("spaces empty", !u.ok && u.len == 0 && !u.tooLong);
  atCopyTyped("", &u);
  expect("empty", !u.ok && !u.tooLong);

  char big[180];
  memset(big, 'A', sizeof(big));
  big[0] = 'A';
  big[1] = 'T';
  big[139] = 0;
  atCopyTyped(big, &u);
  expect("max 139", u.ok && u.len == 139 && u.text[139] == 0 && memcmp(u.text, big, 139) == 0);
  big[139] = 'B';
  big[140] = 0;
  atCopyTyped(big, &u);
  expect("reject 140", !u.ok && u.tooLong && u.len == 0);

  int sec = 99;
  AtCliKind k = atParseCli("lte at! 30 AT+CFUN=1,1", &sec, &u);
  expect("at! cfun", k == AT_CLI_BANG && sec == 30 && exact(&u, "AT+CFUN=1,1"));
  expect("at! not 1,1,1", strcmp(u.text, "AT+CFUN=1,1,1") != 0);

  k = atParseCli("lte at! 10 AT+QGPSCFG=\"outport\",\"none\"", &sec, &u);
  expect("at! quotes", k == AT_CLI_BANG && sec == 10 && exact(&u, "AT+QGPSCFG=\"outport\",\"none\""));

  k = atParseCli("lte at    AT+CFUN=1,1", &sec, &u);
  expect("at lead spaces", k == AT_CLI_AT && sec == -1 && exact(&u, "AT+CFUN=1,1"));

  k = atParseCli("lte at AT+QCFG=\"iotopmode\",0,1", &sec, &u);
  expect("at equals comma", k == AT_CLI_AT && exact(&u, "AT+QCFG=\"iotopmode\",0,1"));

  k = atParseCli("lte at! 181 AT", &sec, &u);
  expect("at! 181 parsed", k == AT_CLI_BANG && sec == 181 && exact(&u, "AT"));
  k = atParseCli("lte at! x AT", &sec, &u);
  expect("at! bad sec", k == AT_CLI_BANG && sec == -1);
  k = atParseCli("lte at ", &sec, &u);
  expect("at empty cmd", k == AT_CLI_AT && !u.ok);
  k = atParseCli("lte at", &sec, &u);
  expect("at no space", k == AT_CLI_NONE);
  k = atParseCli("lte modem reset", &sec, &u);
  expect("reset not at", k == AT_CLI_NONE);

  expect("skip AT", atSkipsSimGate("AT", 2) == 1);
  expect("skip ati", atSkipsSimGate("ati", 3) == 1);
  expect("skip CGMR", atSkipsSimGate("AT+CGMR", 7) == 1);
  expect("skip GSN", atSkipsSimGate("AT+GSN", 6) == 1);
  expect("skip CGSN?", atSkipsSimGate("AT+CGSN?", 8) == 1);
  expect("skip AT?", atSkipsSimGate("AT?", 3) == 1);
  char gsn[16];
  memcpy(gsn, "AT+GSN", 6);
  memcpy(gsn + 6, "+CPIN", 5);
  expect("skip uses len", atSkipsSimGate(gsn, 6) == 1);
  expect("cpin gated", atSkipsSimGate("AT+CPIN?", 8) == 0);
  expect("cfun gated", atSkipsSimGate("AT+CFUN=1,1", 11) == 0);
  expect("cimi gated", atSkipsSimGate("AT+CIMI", 7) == 0);
  expect("qccid gated", atSkipsSimGate("AT+QCCID", 8) == 0);

  if (gFail) {
    printf("FAIL test_at_cmd %d\n", gFail);
    return 1;
  }
  printf("PASS test_at_cmd\n");
  return 0;
}
