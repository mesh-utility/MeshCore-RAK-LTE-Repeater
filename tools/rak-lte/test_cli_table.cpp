#include "CliParse.h"
#include "LteCliTable.h"
#include "RemoteCmd.h"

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
  char blob[8192];
  int n = lteCliHelpText(blob, sizeof(blob));
  expect("help fits", n > 0);
  if (!lteCliHelpConsistent(blob)) {
    int rows = 0;
    const LteCliRow* t = lteCliRows(&rows);
    for (int i = 0; i < rows; i++) {
      if (!t[i].help) continue;
      if (std::strlen(t[i].help) > 159) std::printf("LONG %s (%zu)\n", t[i].name, std::strlen(t[i].help));
      if (!std::strstr(t[i].help, t[i].name)) std::printf("NAME %s\n", t[i].name);
      if (!std::strstr(blob, t[i].help)) std::printf("MISSING %s\n", t[i].name);
    }
  }
  expect("help consistent", lteCliHelpConsistent(blob) == 1);

  const LteCliRow* alias = lteCliByName("lte.ota.auto.hours");
  expect("old hours alias", alias && alias->help == nullptr && lteCliFind("get lte.ota.auto.hours") == alias);
  expect("check names the old alias", std::strstr(blob, "Old name lte.ota.auto.hours") != nullptr);

  expect("at bang wins", lteCliFind("lte at! 10 AT+CSQ") &&
                             std::strcmp(lteCliFind("lte at! 10 AT+CSQ")->name, "lte at!") == 0);
  expect("at stays at", lteCliFind("lte at AT+CSQ") && std::strcmp(lteCliFind("lte at AT+CSQ")->name, "lte at") == 0);
  expect("gps interval key", lteCliFind("set lte.gps.interval 12") &&
                                 std::strcmp(lteCliFind("set lte.gps.interval 12")->name, "lte.gps.interval") == 0);
  expect("bare lte is help", lteCliFind("lte") && std::strcmp(lteCliFind("lte")->name, "lte help") == 0);
  expect("unknown", lteCliFind("lte frob") == nullptr);

  const char* flasher[] = {
      "get lte.apn",
      "set lte.apn hologram",
      "get lte.enroll",
      "set lte.enroll abcdefghijklmnopqrst",
      "set lte.enroll none",
      "get lte.mode",
      "set lte.mode periodic",
      "get lte.url",
      "get lte.id",
      "set lte.id repeater-1",
      "get lte.token",
      "set lte.token tok-example",
      "get lte.interval",
      "set lte.interval 86400",
      "get lte.minv",
      "set lte.minv 3400",
      "get lte.gps",
      "set lte.gps on",
      "get lte.loc",
      "set lte.loc hidden",
      "get lte.gps.interval",
      "set lte.gps.interval 12",
      "get lte.gps.move",
      "set lte.gps.move 200",
      "get lte.gps.mesh",
      "set lte.gps.mesh coarse",
      "get lte.gps.grid",
      "set lte.gps.grid 1000",
      "get lte.gps.last",
      "get lte.ota.check",
      "set lte.ota.check 24",
      "get lte.ota.minv",
      "set lte.ota.minv 3900",
      "lte unenroll",
      "lte checkin",
      "lte status",
      "lte last",
      "lte test",
      "lte modem reset",
      "lte at AT+CSQ",
      "lte at! 10 AT+CSQ",
  };
  bool all = true;
  for (size_t i = 0; i < sizeof(flasher) / sizeof(flasher[0]); i++) {
    if (!lteCliFind(flasher[i])) {
      std::printf("FLASHER MISS %s\n", flasher[i]);
      all = false;
    }
  }
  expect("flasher commands classify", all);
  expect("adc multiplier is not lte", lteCliFind("get adc.multiplier") == nullptr);

  const char* remoteOk[] = {
      "cli lte status",
      "cli get lte",
      "cli lte update check",
      "cli lte update start",
      "cli lte update status",
      "cli set lte.ota.auto on",
      "cli set lte.ota.auto off",
      "cli set lte.ota.check 24",
      "cli set lte.gps on",
      "cli set lte.gps off",
      "cli set lte.gps.interval 12",
      "cli set lte.gps.mesh off",
      "cli set lte.gps.mesh coarse",
  };
  bool remoteMatch = true;
  for (size_t i = 0; i < sizeof(remoteOk) / sizeof(remoteOk[0]); i++) {
    const char* raw = remoteOk[i] + 4;
    const LteCliRow* row = lteCliFind(raw);
    if (!row || (row->access & LTE_ACC_REMOTE) == 0 || !remoteCmdAllowed(remoteOk[i])) {
      std::printf("REMOTE MISS %s\n", remoteOk[i]);
      remoteMatch = false;
    }
  }
  expect("remote bits match allowlist", remoteMatch);

  const LteCliRow* push = lteCliByName("lte.push");
  const LteCliRow* pport = lteCliByName("lte.push.port");
  expect("push not remote", push && pport && (push->access & LTE_ACC_REMOTE) == 0 &&
                                (pport->access & LTE_ACC_REMOTE) == 0);
  expect("push help", push->help && std::strstr(blob, push->help) != nullptr);
  expect("push refused", !remoteCmdAllowed("cli set lte.push on") &&
                             !remoteCmdAllowed("cli set lte.push.port 4010") &&
                             !remoteCmdAllowed("cli get lte.push"));

  int rows = 0;
  const LteCliRow* t = lteCliRows(&rows);
  int documented = 0;
  for (int i = 0; i < rows; i++) {
    if (t[i].help) documented++;
  }
  int lines = 0;
  for (char* p = blob; *p; p++) {
    if (*p == '\n') lines++;
  }
  expect("one help line each", lines == documented && documented > 0);

  const LteCliRow* url = lteCliByName("lte.url");
  expect("url get only", url && url->help && std::strstr(url->help, "get lte.url") &&
                             std::strstr(url->help, "get/set") == nullptr &&
                             std::strstr(url->help, "Read-only"));
  expect("url set still classified so dispatcher can refuse",
         lteCliFind("set lte.url https://example.com") == url);
  expect("url set refused text",
         std::strcmp(lteCliUrlFixedReply(), "Err - lte.url is fixed in firmware") == 0);
  expect("url not remote", url && (url->access & LTE_ACC_REMOTE) == 0);
  expect("url set remote refused",
         !remoteCmdAllowed("cli set lte.url https://lte-portal.mesh-utility.org") &&
             !remoteCmdAllowed("cli get lte.url"));
  expect("lte off gone from table", lteCliByName("lte off") == nullptr &&
                                        lteCliFind("lte off") == nullptr);
  expect("lte off not in help", std::strstr(blob, "lte off") == nullptr);
  expect("lte off refused text",
         std::strcmp(lteCliOffRemovedReply(), "Err - LTE stays on (lte off removed)") == 0);
  expect("help page 1 has no off", std::strstr(lteCliHelpPage1(1), " off") == nullptr &&
                                       std::strstr(lteCliHelpPage1(0), " off") == nullptr &&
                                       std::strstr(lteCliHelpPage1(1), "reset abort") != nullptr);
  expect("help page 2 get url", std::strstr(lteCliHelpPage2(), "get lte.url") != nullptr &&
                                    std::strstr(lteCliHelpPage2(), "set/get lte.url") == nullptr);

  expect("apn preset 1nce", std::strcmp(lteResolveApnPreset("1nce"), "iot.1nce.net") == 0);
  expect("apn preset 1NCE case", std::strcmp(lteResolveApnPreset("1NCE"), "iot.1nce.net") == 0);
  expect("apn preset simbase", std::strcmp(lteResolveApnPreset("simbase"), "simbase") == 0);
  expect("apn preset hologram", std::strcmp(lteResolveApnPreset("hologram"), "hologram") == 0);
  expect("apn full string passthrough", std::strcmp(lteResolveApnPreset("iot.1nce.net"), "iot.1nce.net") == 0);
  expect("apn custom passthrough", std::strcmp(lteResolveApnPreset("custom.iot.apn"), "custom.iot.apn") == 0);
  expect("apn blank clears", std::strcmp(lteResolveApnPreset(""), "") == 0);

  if (gFail) {
    std::printf("FAIL test_cli_table %d\n", gFail);
    return 1;
  }
  std::printf("PASS test_cli_table\n");
  return 0;
}
