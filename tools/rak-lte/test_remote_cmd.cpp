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
  expect("channel refused", !remoteCmdAllowed("cli set lte.ota.channel beta"));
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
  expect("non lte cli", !remoteCmdAllowed("cli advert") && !remoteCmdAllowed("cli set name foo"));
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
