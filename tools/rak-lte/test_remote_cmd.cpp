// Host checks for the portal command allowlist and the commands-body splitter.

#include "RemoteCmd.h"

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

static const char* kTok = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ1234567";

int main() {
  expect("update check", remoteCmdAllowed("cli lte update check"));
  expect("sensors read", remoteCmdAllowed("cli sensors read"));
  expect("sensors still", remoteCmdAllowed("cli sensors"));
  expect("sensors read trailing space refused", !remoteCmdAllowed("cli sensors read "));
  expect("sensors read upper refused", !remoteCmdAllowed("cli sensors READ"));
  expect("sensors read extra word refused", !remoteCmdAllowed("cli sensors read all"));
  expect("sensors set refused", !remoteCmdAllowed("cli sensors set x 1"));
  expect("sensor set refused", !remoteCmdAllowed("cli sensor set gps 0"));
  expect("sensors readx refused", !remoteCmdAllowed("cli sensors readx"));
  expect("update start", remoteCmdAllowed("cli lte update start"));
  expect("lte status", remoteCmdAllowed("cli lte status"));
  expect("update status", remoteCmdAllowed("cli lte update status"));
  expect("get lte", remoteCmdAllowed("cli get lte"));
  expect("ota auto on", remoteCmdAllowed("cli set lte.ota.auto on"));
  expect("ota auto off", remoteCmdAllowed("cli set lte.ota.auto off"));
  expect("ota check 1", remoteCmdAllowed("cli set lte.ota.check 1"));
  expect("ota check 720", remoteCmdAllowed("cli set lte.ota.check 720"));
  expect("ota check 060", remoteCmdAllowed("cli set lte.ota.check 060"));
  expect("ota check 0", !remoteCmdAllowed("cli set lte.ota.check 0"));
  expect("ota check 00", !remoteCmdAllowed("cli set lte.ota.check 00"));
  expect("ota check 721", !remoteCmdAllowed("cli set lte.ota.check 721"));
  expect("ota check 0001", !remoteCmdAllowed("cli set lte.ota.check 0001"));
  expect("gps on", remoteCmdAllowed("cli set lte.gps on"));
  expect("gps off", remoteCmdAllowed("cli set lte.gps off"));
  expect("gps int 0", remoteCmdAllowed("cli set lte.gps.interval 0"));
  expect("gps int 168", remoteCmdAllowed("cli set lte.gps.interval 168"));
  expect("gps int 169", !remoteCmdAllowed("cli set lte.gps.interval 169"));
  expect("mesh off", remoteCmdAllowed("cli set lte.gps.mesh off"));
  expect("mesh coarse", remoteCmdAllowed("cli set lte.gps.mesh coarse"));
  expect("mesh precise", !remoteCmdAllowed("cli set lte.gps.mesh precise"));
  expect("interval 60", remoteCmdAllowed("checkin_interval 60"));
  expect("interval 060", remoteCmdAllowed("checkin_interval 060"));
  expect("interval 604800", remoteCmdAllowed("checkin_interval 604800"));
  expect("interval 59", !remoteCmdAllowed("checkin_interval 59"));
  expect("interval 604801", !remoteCmdAllowed("checkin_interval 604801"));
  expect("interval two spaces", !remoteCmdAllowed("checkin_interval  60"));
  expect("interval one digit", !remoteCmdAllowed("checkin_interval 9"));
  expect("reboot", remoteCmdAllowed("reboot"));
  expect("locate", remoteCmdAllowed("locate"));
  expect("gps alias", remoteCmdAllowed("gps"));
  expect("loc alias", remoteCmdAllowed("loc"));

  char tok[80];
  snprintf(tok, sizeof(tok), "cli set lte.token %s", kTok);
  expect("token 43 refused (no remote rotation)", !remoteCmdAllowed(tok));
  snprintf(tok, sizeof(tok), "cli set lte.token %s", "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ123456");
  expect("token 42", !remoteCmdAllowed(tok));
  snprintf(tok, sizeof(tok), "cli set lte.token %s", "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ12345678");
  expect("token 44", !remoteCmdAllowed(tok));
  snprintf(tok, sizeof(tok), "cli set lte.token %s+", kTok);
  expect("token plus", !remoteCmdAllowed(tok));

  expect("case", !remoteCmdAllowed("CLI LTE STATUS") && !remoteCmdAllowed("Locate") && !remoteCmdAllowed("Reboot"));
  expect("leading space", !remoteCmdAllowed(" locate") && !remoteCmdAllowed(" reboot"));
  expect("trailing space", !remoteCmdAllowed("reboot ") && !remoteCmdAllowed("locate ") &&
                              !remoteCmdAllowed("cli lte status "));
  expect("double space", !remoteCmdAllowed("cli  lte status"));
  expect("newline inject", !remoteCmdAllowed("locate\nreboot") && !remoteCmdAllowed("reboot\npoweroff"));
  expect("url refused", !remoteCmdAllowed("cli set lte.url https://lte-portal.mesh-utility.org") &&
                            !remoteCmdAllowed("cli get lte.url"));
  expect("lte off refused", !remoteCmdAllowed("cli lte off") && !remoteCmdAllowed("lte off"));
  expect("ota url refused", !remoteCmdAllowed("cli set lte.ota.url https://example.com/a"));
  expect("pubkey refused", !remoteCmdAllowed("cli set lte.ota.pubkey default"));
  expect("channel beta", remoteCmdAllowed("cli set lte.ota.channel beta"));
  expect("channel stable", remoteCmdAllowed("cli set lte.ota.channel stable"));
  expect("channel get", remoteCmdAllowed("cli get lte.ota.channel"));
  expect("channel other value refused", !remoteCmdAllowed("cli set lte.ota.channel") &&
                                            !remoteCmdAllowed("cli set lte.ota.channel ") &&
                                            !remoteCmdAllowed("cli set lte.ota.channel nightly") &&
                                            !remoteCmdAllowed("cli set lte.ota.channel Beta") &&
                                            !remoteCmdAllowed("cli set lte.ota.channel STABLE") &&
                                            !remoteCmdAllowed("cli set lte.ota.channel beta ") &&
                                            !remoteCmdAllowed("cli set lte.ota.channel  beta") &&
                                            !remoteCmdAllowed("cli set lte.ota.channel beta stable"));
  expect("channel url refused", !remoteCmdAllowed("cli set lte.ota.channel https://example.com/a.manifest") &&
                                    !remoteCmdAllowed("cli set lte.ota.channel stable https://example.com/a") &&
                                    !remoteCmdAllowed("cli set lte.ota.url stable") &&
                                    !remoteCmdAllowed("cli set lte.url stable"));
  expect("channel newline inject refused", !remoteCmdAllowed("cli set lte.ota.channel beta\ncli set lte.url x") &&
                                               !remoteCmdAllowed("cli set lte.ota.channel stable\rreboot"));
  expect("tls refused", !remoteCmdAllowed("cli set lte.tls off"));
  expect("enroll refused", !remoteCmdAllowed("cli set lte.enroll abcdefghijklmnopqrst"));
  expect("unenroll refused", !remoteCmdAllowed("cli lte unenroll") && !remoteCmdAllowed("lte unenroll"));
  expect("simdet refused", !remoteCmdAllowed("cli lte simdet off") &&
                              !remoteCmdAllowed("cli lte simdet auto") &&
                              !remoteCmdAllowed("cli set lte.simdet off") &&
                              !remoteCmdAllowed("cli set lte.simdet on"));
  expect("modem reset refused", !remoteCmdAllowed("cli lte modem reset") &&
                                    !remoteCmdAllowed("lte modem reset"));
  expect("unenroll trailing space", !remoteCmdAllowed("cli lte unenroll "));
  expect("id refused", !remoteCmdAllowed("cli set lte.id ab12"));
  // lte.cmdpoll was removed; still refused remotely because it is unknown.
  expect("cmdpoll refused", !remoteCmdAllowed("cli set lte.cmdpoll 60"));
  expect("push refused", !remoteCmdAllowed("cli set lte.push on") &&
                             !remoteCmdAllowed("cli set lte.push off") &&
                             !remoteCmdAllowed("cli get lte.push") &&
                             !remoteCmdAllowed("cli set lte.push.port 4010") &&
                             !remoteCmdAllowed("cli get lte.push.port"));
  expect("loc refused", !remoteCmdAllowed("cli set lte.loc hidden"));
  expect("mode refused", !remoteCmdAllowed("cli set lte.mode off"));
  expect("poweroff refused", !remoteCmdAllowed("poweroff") && !remoteCmdAllowed("shutdown"));
  expect("cli reboot refused", !remoteCmdAllowed("cli reboot"));
  // Portal repeater CLI.
  expect("cli advert", remoteCmdAllowed("cli advert"));
  expect("cli set name", remoteCmdAllowed("cli set name foo") && remoteCmdAllowed("cli set name Bench Repeater"));
  expect("cli read-only", remoteCmdAllowed("cli ver") && remoteCmdAllowed("cli neighbors") &&
                              remoteCmdAllowed("cli stats-core") && remoteCmdAllowed("cli clock") &&
                              remoteCmdAllowed("cli lte ver") && remoteCmdAllowed("cli lte last 5") &&
                              remoteCmdAllowed("cli lte update abort") && remoteCmdAllowed("cli lte ufs ls"));
  expect("cli get safe", remoteCmdAllowed("cli get radio") && remoteCmdAllowed("cli get tx") &&
                             remoteCmdAllowed("cli get lte.ota.channel") && remoteCmdAllowed("cli get lte.apn"));
  expect("cli get secret refused", !remoteCmdAllowed("cli get prv.key") && !remoteCmdAllowed("cli get guest.password") &&
                                       !remoteCmdAllowed("cli get ro.password") && !remoteCmdAllowed("cli get bridge.secret") &&
                                       !remoteCmdAllowed("cli get lte.token") && !remoteCmdAllowed("cli get lte.enroll") &&
                                       !remoteCmdAllowed("cli get acl"));
  expect("cli get position refused", !remoteCmdAllowed("cli get lat") && !remoteCmdAllowed("cli get lon") &&
                                         !remoteCmdAllowed("cli get lte.gps.last"));
  expect("cli set tuning", remoteCmdAllowed("cli set tx 22") && remoteCmdAllowed("cli set radio 910.525,62.5,7,5") &&
                               remoteCmdAllowed("cli set repeat on") && remoteCmdAllowed("cli set lte.interval 86400") &&
                               remoteCmdAllowed("cli set lte.clock.auto on"));
  expect("cli set refused", !remoteCmdAllowed("cli set prv.key 00") && !remoteCmdAllowed("cli set guest.password x") &&
                                !remoteCmdAllowed("cli password x") && !remoteCmdAllowed("cli set lat 1.0") &&
                                !remoteCmdAllowed("cli set lte.apn hologram") && !remoteCmdAllowed("cli set lte.interval 59") &&
                                !remoteCmdAllowed("cli set tx 22;reboot") && !remoteCmdAllowed("cli set allow.read.only on") &&
                                !remoteCmdAllowed("cli set advert.loc share") && !remoteCmdAllowed("cli set bridge.secret x"));
  expect("cli dangerous refused", !remoteCmdAllowed("cli erase") && !remoteCmdAllowed("cli start ota") &&
                                      !remoteCmdAllowed("cli poweroff") && !remoteCmdAllowed("cli shutdown") &&
                                      !remoteCmdAllowed("cli clkreboot") && !remoteCmdAllowed("cli lte abort") &&
                                      !remoteCmdAllowed("cli lte test") && !remoteCmdAllowed("cli lte gps") &&
                                      !remoteCmdAllowed("cli lte ufs rm a.bin") && !remoteCmdAllowed("cli lte ufs put a 10") &&
                                      !remoteCmdAllowed("cli log erase") && !remoteCmdAllowed("cli setperm 00 3") &&
                                      !remoteCmdAllowed("cli gps setloc") && !remoteCmdAllowed("cli powersaving on"));
  // Modem AT through the firmware.
  expect("at query", remoteCmdAllowed("cli lte at AT+CSQ") && remoteCmdAllowed("cli lte at AT+CEREG?") &&
                         remoteCmdAllowed("cli lte at ATI") && remoteCmdAllowed("cli lte at at+cops?") &&
                         remoteCmdAllowed("cli lte at AT+CFUN?") && remoteCmdAllowed("cli lte at AT+CFUN=?") &&
                         remoteCmdAllowed("cli lte at AT+QNWINFO") && remoteCmdAllowed("cli lte at AT+QCFG=\"band\"") &&
                         remoteCmdAllowed("cli lte at AT+QENG=\"servingcell\"") &&
                         remoteCmdAllowed("cli lte at AT+QPING=1,\"8.8.8.8\""));
  expect("at bang", remoteCmdAllowed("cli lte at! 30 AT+COPS=?") && remoteCmdAllowed("cli lte at! 60 AT+QCSQ") &&
                        !remoteCmdAllowed("cli lte at! 61 AT+CSQ") && !remoteCmdAllowed("cli lte at! 0 AT+CSQ") &&
                        !remoteCmdAllowed("cli lte at! AT+CSQ"));
  expect("at power/reset refused", !remoteCmdAllowed("cli lte at AT+CFUN=0") && !remoteCmdAllowed("cli lte at AT+CFUN=1,1") &&
                                       !remoteCmdAllowed("cli lte at AT+QPOWD") && !remoteCmdAllowed("cli lte at AT+QPOWD=1") &&
                                       !remoteCmdAllowed("cli lte at ATZ") && !remoteCmdAllowed("cli lte at AT&F") &&
                                       !remoteCmdAllowed("cli lte at AT&W") && !remoteCmdAllowed("cli lte at AT+QSCLK=1"));
  expect("at erase refused", !remoteCmdAllowed("cli lte at AT+QFDEL=\"*\"") && !remoteCmdAllowed("cli lte at AT+QPRTPARA=3") &&
                                 !remoteCmdAllowed("cli lte at AT+QFOTADL=\"http://x\"") &&
                                 !remoteCmdAllowed("cli lte at AT+QFLST?"));
  expect("at config writes refused", !remoteCmdAllowed("cli lte at AT+CGDCONT=1,\"IP\",\"x\"") &&
                                         !remoteCmdAllowed("cli lte at AT+QICSGP=1,1,\"x\"") &&
                                         !remoteCmdAllowed("cli lte at AT+QSSLCFG=\"seclevel\",1,0") &&
                                         !remoteCmdAllowed("cli lte at AT+QCFG=\"band\",0,0,0") &&
                                         !remoteCmdAllowed("cli lte at AT+COPS=2") && !remoteCmdAllowed("cli lte at AT+CGATT=0") &&
                                         !remoteCmdAllowed("cli lte at AT+QIDEACT=1") && !remoteCmdAllowed("cli lte at AT+IPR=9600") &&
                                         !remoteCmdAllowed("cli lte at ATE0") && !remoteCmdAllowed("cli lte at AT+CPIN=1234") &&
                                         !remoteCmdAllowed("cli lte at AT+CPSMS=1") && !remoteCmdAllowed("cli lte at AT+CLCK=\"SC\",1,\"1234\""));
  expect("at secret/position refused", !remoteCmdAllowed("cli lte at AT+QCCID") && !remoteCmdAllowed("cli lte at AT+CCID") &&
                                           !remoteCmdAllowed("cli lte at AT+QGPSLOC=2") && !remoteCmdAllowed("cli lte at AT+QGPS?"));
  expect("at chained refused", !remoteCmdAllowed("cli lte at AT+CSQ;+CFUN=0") && !remoteCmdAllowed("cli lte at CSQ") &&
                                   !remoteCmdAllowed("cli lte at  AT+CSQ") && !remoteCmdAllowed("cli lte at"));
  {
    char t1[96];
    snprintf(t1, sizeof(t1), "lat=40.123456 lon=-76.654321 v=4.01 ip 10.1.2.3");
    remoteRedact(t1, sizeof(t1));
    expect("redact coords", strcmp(t1, "lat=[pos] lon=[pos] v=4.01 ip 10.1.2.3") == 0);
    snprintf(t1, sizeof(t1), "+QCCID: 8901260123456789012");
    remoteRedact(t1, sizeof(t1));
    expect("redact iccid", strcmp(t1, "+QCCID: ..9012") == 0);
    snprintf(t1, sizeof(t1), "+QGPSLOC: 4007.4074N,07639.2593W");
    remoteRedact(t1, sizeof(t1));
    expect("redact ddmm", strstr(t1, "4007") == nullptr && strstr(t1, "07639") == nullptr);
    snprintf(t1, sizeof(t1), "+CSQ: 18,99 OK");
    remoteRedact(t1, sizeof(t1));
    expect("redact keeps plain", strcmp(t1, "+CSQ: 18,99 OK") == 0);
  }
  expect("update local", !remoteCmdAllowed("cli lte update local"));
  expect("update force", !remoteCmdAllowed("cli lte update start force") && !remoteCmdAllowed("cli lte update force"));
  expect("empty", !remoteCmdAllowed("") && !remoteCmdAllowed(nullptr));

  LteCmdLine lines[8];
  int n = lteParseCommandLines("c1\tlocate\n", lines, 6);
  expect("one line", n == 1 && strcmp(lines[0].id, "c1") == 0 && strcmp(lines[0].text, "locate") == 0);
  n = lteParseCommandLines("c1\tlocate\nreboot\n", lines, 6);
  expect("newline not a second cmd", n == 1 && strcmp(lines[0].text, "locate") == 0);
  n = lteParseCommandLines("c1\tlocate\nextra\tpoweroff\n", lines, 6);
  expect("second tab line", n == 2 && strcmp(lines[1].id, "extra") == 0 && strcmp(lines[1].text, "poweroff") == 0);
  n = lteParseCommandLines("c1\tcli lte status\rpoweroff\n", lines, 6);
  expect("cr joins", n == 1 && strcmp(lines[0].text, "cli lte statuspoweroff") == 0);
  expect("joined refused", !remoteCmdAllowed(lines[0].text));
  const char* noise =
      "HTTP/1.1 200 OK\n"
      "\n"
      "+QHTTPGET: 0,200\n"
      "OK\n"
      "CONNECT\n"
      "{}\n"
      "c1\tcli lte status\n"
      "c2\treboot\n";
  n = lteParseCommandLines(noise, lines, 6);
  expect("noise skipped", n == 2 && strcmp(lines[0].text, "cli lte status") == 0 && strcmp(lines[1].text, "reboot") == 0);
  n = lteParseCommandLines("a\tlocate\nb\tlocate\nc\tlocate\nd\tlocate\ne\tlocate\nf\tlocate\ng\tlocate\n", lines, 6);
  expect("cap 6", n == 6);
  expect("null body", lteParseCommandLines(nullptr, lines, 6) == 0);

  if (gFail) {
    printf("FAIL test_remote_cmd %d\n", gFail);
    return 1;
  }
  printf("PASS test_remote_cmd\n");
  return 0;
}
