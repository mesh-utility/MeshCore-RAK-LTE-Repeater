// Host check: an old /lte.cfg that still contains text-message keys loads.
//
// The firmware loader is loadCfg() in LteCheckin.cpp. It opens LittleFS and
// applies GPS, TLS, and OTA keys, so it is not compiled on the host. The
// mode and legacy-key policy it calls lives in LteCfgText.h. This file
// feeds an old blob through that same policy.

#include "LteCfgText.h"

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

static const char* kOld =
    "url=https://worker.example\n"
    "id=repeater-1\n"
    "token=tok-example\n"
    "apn=hologram\n"
    "interval=3600\n"
    "minv=3400\n"
    "mode=sms\n"
    "sms_allow=+15551212\n"
    "sms_pass=secret-pass\n"
    "sms_key=0123456789abcdef\n"
    "sms_ctr=9\n"
    "tls=verify\n"
    "gps=on\n"
    "ota_auto=off\n";

int main() {
  expect("legacy names", lteCfgLegacySmsKey("sms_allow") && lteCfgLegacySmsKey("sms_pass") &&
                             lteCfgLegacySmsKey("sms_key") && lteCfgLegacySmsKey("sms_ctr"));
  expect("kept names", !lteCfgLegacySmsKey("url") && !lteCfgLegacySmsKey("mode") &&
                           !lteCfgLegacySmsKey("tls") && !lteCfgLegacySmsKey("ota_auto") &&
                           !lteCfgLegacySmsKey("sms") && !lteCfgLegacySmsKey(nullptr));
  expect("mode off", lteCfgModeFromText("off") == LteCfgMode::Off);
  expect("mode periodic", lteCfgModeFromText("periodic") == LteCfgMode::Periodic);
  expect("mode sms is periodic", lteCfgModeFromText("sms") == LteCfgMode::Periodic);
  expect("mode junk is periodic", lteCfgModeFromText("weekly") == LteCfgMode::Periodic &&
                                      lteCfgModeFromText("") == LteCfgMode::Periodic &&
                                      lteCfgModeFromText(nullptr) == LteCfgMode::Periodic);
  expect("saved name", strcmp(lteCfgModeName(LteCfgMode::Off), "off") == 0 &&
                           strcmp(lteCfgModeName(LteCfgMode::Periodic), "periodic") == 0 &&
                           strcmp(lteCfgModeName(LteCfgMode::Periodic), "sms") != 0);

  LteCfgScan s;
  expect("scan old", lteCfgScan(kOld, &s));
  expect("old mode periodic", s.saw_mode && s.mode == LteCfgMode::Periodic &&
                                  strcmp(lteCfgModeName(s.mode), "periodic") == 0);
  expect("old url", strcmp(s.url, "https://worker.example") == 0);
  expect("old id", strcmp(s.id, "repeater-1") == 0);
  expect("old token kept", strcmp(s.token, "tok-example") == 0);
  expect("old interval", s.saw_interval && s.interval == 3600u);
  expect("old minv", s.saw_minv && s.minv == 3400);
  expect("four legacy keys", s.legacy_sms == 4);
  expect("neighbor keys kept aside", s.other >= 3);
  expect("pass not stored as url", strcmp(s.url, "secret-pass") != 0);
  expect("key not stored as token", strcmp(s.token, "0123456789abcdef") != 0);

  const char* offFirst = "mode=off\nsms_key=0123456789abcdef\nsms_ctr=3\nurl=https://a.example\n";
  expect("off stays off", lteCfgScan(offFirst, &s) && s.mode == LteCfgMode::Off && s.legacy_sms == 2 &&
                              strcmp(s.url, "https://a.example") == 0);

  const char* lastWins = "mode=sms\nmode=off\n";
  expect("later off wins", lteCfgScan(lastWins, &s) && s.mode == LteCfgMode::Off && s.legacy_sms == 0);
  const char* smsLast = "mode=off\nmode=sms\n";
  expect("later sms is periodic", lteCfgScan(smsLast, &s) && s.mode == LteCfgMode::Periodic);

  const char* plain = "mode=periodic\ninterval=60\n";
  expect("periodic stays", lteCfgScan(plain, &s) && s.mode == LteCfgMode::Periodic && s.interval == 60u &&
                               s.legacy_sms == 0);

  expect("missing mode defaults", lteCfgScan("url=https://b.example\n", &s) && !s.saw_mode &&
                                      s.mode == LteCfgMode::Periodic &&
                                      strcmp(s.url, "https://b.example") == 0);
  expect("blank and junk", lteCfgScan("\n# note\nfoo=bar\n", &s) && s.other == 1 && s.legacy_sms == 0 &&
                               s.mode == LteCfgMode::Periodic);
  expect("empty", lteCfgScan("", &s) && s.mode == LteCfgMode::Periodic && s.legacy_sms == 0);
  expect("null rejected", !lteCfgScan(nullptr, &s) && !lteCfgScan("mode=off\n", nullptr));

  expect("defaults when new keys missing",
         lteCfgScan("mode=off\n", &s) && !s.saw_cmdpoll && s.cmdpoll == 60u && !s.saw_loc &&
             strcmp(s.loc, "hidden") == 0 && s.enroll[0] == 0);
  expect("cmdpoll clamp", lteCfgCmdPollClamp(0, false) == 60u && lteCfgCmdPollClamp(0, true) == 0u &&
                              lteCfgCmdPollClamp(15, true) == 15u && lteCfgCmdPollClamp(3600, true) == 3600u &&
                              lteCfgCmdPollClamp(14, true) == 60u && lteCfgCmdPollClamp(3601, true) == 60u);
  const char* neu =
      "url=https://lte-portal.mesh-utility.org\n"
      "id=ab12-cd\n"
      "token=tok-example\n"
      "interval=3600\n"
      "minv=3400\n"
      "mode=periodic\n"
      "enroll=abcdefghijklmnopqrst\n"
      "cmdpoll=30\n"
      "loc=exact\n"
      "sms_key=0123456789abcdef\n"
      "foo=bar\n";
  expect("scan new", lteCfgScan(neu, &s));
  expect("new enroll kept", strcmp(s.enroll, "abcdefghijklmnopqrst") == 0);
  expect("new cmdpoll", s.saw_cmdpoll && s.cmdpoll == 30u);
  expect("exact alias is precise", s.saw_loc && strcmp(s.loc, "precise") == 0);
  expect("sms still legacy", s.legacy_sms == 1);
  expect("foo still other", s.other == 1);
  expect("url not rewritten", strcmp(s.url, "https://lte-portal.mesh-utility.org") == 0);

  char roundb[800];
  expect("format", lteCfgFormat(&s, roundb, sizeof(roundb)) > 0);
  expect("format drops sms", strstr(roundb, "sms_") == nullptr && strstr(roundb, "foo=") == nullptr);
  expect("format keeps enroll", strstr(roundb, "enroll=abcdefghijklmnopqrst\n") != nullptr);
  LteCfgScan r;
  expect("round trip scan", lteCfgScan(roundb, &r));
  expect("round mode", r.mode == s.mode && r.saw_mode);
  expect("round url", strcmp(r.url, s.url) == 0);
  expect("round id", strcmp(r.id, s.id) == 0);
  expect("round token", strcmp(r.token, s.token) == 0);
  expect("round interval", r.saw_interval && r.interval == s.interval);
  expect("round minv", r.saw_minv && r.minv == s.minv);
  expect("round enroll", strcmp(r.enroll, s.enroll) == 0);
  expect("round cmdpoll", r.cmdpoll == s.cmdpoll);
  expect("round loc", strcmp(r.loc, "precise") == 0 && r.legacy_sms == 0);

  expect("cmdpoll 0 stays off", lteCfgScan("cmdpoll=0\n", &s) && s.saw_cmdpoll && s.cmdpoll == 0u);
  expect("cmdpoll junk is 60", lteCfgScan("cmdpoll=5\ncmdpoll=abc\n", &s) && s.cmdpoll == 60u);
  expect("cmdpoll 15 and 3600", lteCfgScan("cmdpoll=15\n", &s) && s.cmdpoll == 15u &&
                                    lteCfgScan("cmdpoll=3600\n", &s) && s.cmdpoll == 3600u &&
                                    lteCfgScan("cmdpoll=3601\n", &s) && s.cmdpoll == 60u);
  expect("loc aliases", lteCfgScan("loc=none\n", &s) && strcmp(s.loc, "hidden") == 0 &&
                            lteCfgScan("loc=coarse\n", &s) && strcmp(s.loc, "coarse") == 0 &&
                            lteCfgScan("loc=precise\n", &s) && strcmp(s.loc, "precise") == 0);
  expect("bad loc is hidden not other", lteCfgScan("loc=nope\nfoo=bar\n", &s) && s.saw_loc &&
                                            strcmp(s.loc, "hidden") == 0 && s.other == 1);
  expect("legacy file still has no enroll", lteCfgScan(kOld, &s) && s.enroll[0] == 0 && s.cmdpoll == 60u &&
                                                strcmp(s.loc, "hidden") == 0 &&
                                                strcmp(s.url, "https://worker.example") == 0);
  expect("empty enroll omitted", lteCfgScan("mode=off\n", &s) && lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 &&
                                     strstr(roundb, "enroll=") == nullptr && strstr(roundb, "cmdpoll=60\n") != nullptr &&
                                     strstr(roundb, "loc=hidden\n") != nullptr);
  expect("format null", lteCfgFormat(nullptr, roundb, sizeof(roundb)) < 0 && lteCfgFormat(&s, nullptr, 8) < 0);

  if (gFail) {
    printf("FAIL test_lte_cfg %d\n", gFail);
    return 1;
  }
  printf("PASS test_lte_cfg\n");
  return 0;
}
