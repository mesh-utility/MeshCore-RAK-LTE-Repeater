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
  expect("old url ignored", s.url[0] == 0);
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
                              s.url[0] == 0);

  const char* lastWins = "mode=sms\nmode=off\n";
  expect("later off wins", lteCfgScan(lastWins, &s) && s.mode == LteCfgMode::Off && s.legacy_sms == 0);
  const char* smsLast = "mode=off\nmode=sms\n";
  expect("later sms is periodic", lteCfgScan(smsLast, &s) && s.mode == LteCfgMode::Periodic);

  const char* plain = "mode=periodic\ninterval=60\n";
  expect("periodic stays", lteCfgScan(plain, &s) && s.mode == LteCfgMode::Periodic && s.interval == 60u &&
                               s.legacy_sms == 0);

  expect("missing mode defaults", lteCfgScan("url=https://b.example\n", &s) && !s.saw_mode &&
                                      s.mode == LteCfgMode::Periodic && s.url[0] == 0);
  expect("blank and junk", lteCfgScan("\n# note\nfoo=bar\n", &s) && s.other == 1 && s.legacy_sms == 0 &&
                               s.mode == LteCfgMode::Periodic);
  expect("empty", lteCfgScan("", &s) && s.mode == LteCfgMode::Periodic && s.legacy_sms == 0);
  expect("null rejected", !lteCfgScan(nullptr, &s) && !lteCfgScan("mode=off\n", nullptr));

  expect("defaults when new keys missing",
         lteCfgScan("mode=off\n", &s) && !s.saw_loc && strcmp(s.loc, "hidden") == 0 && s.enroll[0] == 0);
  expect("cmdpoll is a legacy ignored key",
         lteCfgLegacyCmdPollKey("cmdpoll") && !lteCfgLegacyCmdPollKey("interval") &&
             !lteCfgLegacyCmdPollKey(nullptr));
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
  expect("exact alias is precise", s.saw_loc && strcmp(s.loc, "precise") == 0);
  expect("sms still legacy", s.legacy_sms == 1);
  expect("foo still other", s.other == 1);
  expect("url not stored", s.url[0] == 0);

  char roundb[800];
  expect("format", lteCfgFormat(&s, roundb, sizeof(roundb)) > 0);
  expect("format drops sms", strstr(roundb, "sms_") == nullptr && strstr(roundb, "foo=") == nullptr);
  expect("format drops cmdpoll", strstr(roundb, "cmdpoll") == nullptr);
  expect("format keeps enroll", strstr(roundb, "enroll=abcdefghijklmnopqrst\n") != nullptr);
  LteCfgScan r;
  expect("round trip scan", lteCfgScan(roundb, &r));
  expect("round mode", r.mode == s.mode && r.saw_mode);
  expect("round url omitted", r.url[0] == 0 && strstr(roundb, "url=") == nullptr);
  expect("round id", strcmp(r.id, s.id) == 0);
  expect("round token", strcmp(r.token, s.token) == 0);
  expect("round interval", r.saw_interval && r.interval == s.interval);
  expect("round minv", r.saw_minv && r.minv == s.minv);
  expect("round enroll", strcmp(r.enroll, s.enroll) == 0);
  expect("round loc", strcmp(r.loc, "precise") == 0 && r.legacy_sms == 0);

  expect("old cmdpoll still loads",
         lteCfgScan("cmdpoll=60\nurl=https://worker.example\ninterval=3600\n", &s) &&
             s.saw_interval && s.interval == 3600u && s.url[0] == 0 &&
             s.legacy_sms == 0 && s.other == 0);
  expect("saved cfg has no cmdpoll line",
         lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 && strstr(roundb, "cmdpoll") == nullptr &&
             strstr(roundb, "interval=3600\n") != nullptr);
  expect("cmdpoll junk is ignored",
         lteCfgScan("cmdpoll=5\ncmdpoll=abc\ninterval=60\n", &s) && s.saw_interval && s.interval == 60u &&
             s.other == 0);
  expect("loc aliases", lteCfgScan("loc=none\n", &s) && strcmp(s.loc, "hidden") == 0 &&
                            lteCfgScan("loc=coarse\n", &s) && strcmp(s.loc, "coarse") == 0 &&
                            lteCfgScan("loc=precise\n", &s) && strcmp(s.loc, "precise") == 0);
  expect("bad loc keeps default precise not other", lteCfgScan("loc=nope\nfoo=bar\n", &s) && s.saw_loc &&
                                            strcmp(s.loc, "precise") == 0 && s.other == 1);
  expect("legacy file still has no enroll", lteCfgScan(kOld, &s) && s.enroll[0] == 0 &&
                                                strcmp(s.loc, "hidden") == 0 && s.url[0] == 0);
  expect("empty enroll omitted", lteCfgScan("mode=off\n", &s) && lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 &&
                                     strstr(roundb, "enroll=") == nullptr && strstr(roundb, "cmdpoll") == nullptr &&
                                     strstr(roundb, "loc=hidden\n") != nullptr);
  expect("format null", lteCfgFormat(nullptr, roundb, sizeof(roundb)) < 0 && lteCfgFormat(&s, nullptr, 8) < 0);

  const char* enrolled =
      "url=https://lte-portal.mesh-utility.org\n"
      "id=ab12-cd\n"
      "token=tok-example\n"
      "apn=hologram\n"
      "interval=3600\n"
      "minv=3400\n"
      "mode=periodic\n"
      "tls=verify\n"
      "gps=on\n"
      "clock_auto=on\n"
      "loc=hidden\n"
      "enroll=abcdefghijklmnopqrst\n"
      "ota_check=24\n"
      "foo=bar\n";
  char cleared[1200];
  int cn = lteCfgUnenrollText(enrolled, cleared, sizeof(cleared));
  expect("unenroll length", cn > 0 && cleared[cn] == 0);
  expect("unenroll drops enroll", strstr(cleared, "enroll=") == nullptr);
  expect("unenroll id placeholder", strstr(cleared, "id=" LTE_CFG_DEFAULT_ID "\n") != nullptr &&
                                        strstr(cleared, "id=ab12-cd") == nullptr);
  expect("unenroll token placeholder", strstr(cleared, "token=" LTE_CFG_DEFAULT_TOKEN "\n") != nullptr &&
                                           strstr(cleared, "token=tok-example") == nullptr);
  expect("unenroll drops url", strstr(cleared, "url=") == nullptr);
  expect("unenroll keeps apn", strstr(cleared, "apn=hologram\n") != nullptr);
  expect("unenroll keeps interval", strstr(cleared, "interval=3600\n") != nullptr);
  expect("unenroll keeps minv", strstr(cleared, "minv=3400\n") != nullptr);
  expect("unenroll keeps mode", strstr(cleared, "mode=periodic\n") != nullptr);
  expect("unenroll keeps loc", strstr(cleared, "loc=hidden\n") != nullptr);
  expect("unenroll keeps gps", strstr(cleared, "gps=on\n") != nullptr);
  expect("unenroll keeps ota", strstr(cleared, "ota_check=24\n") != nullptr);
  expect("unenroll keeps foo", strstr(cleared, "foo=bar\n") != nullptr);
  expect("unenroll keeps clock", strstr(cleared, "clock_auto=on\n") != nullptr);
  expect("unenroll keeps tls", strstr(cleared, "tls=verify\n") != nullptr);

  const char* noCreds = "url=https://example.com\napn=x\ninterval=60\n";
  expect("unenroll appends placeholders",
         lteCfgUnenrollText(noCreds, cleared, sizeof(cleared)) > 0 &&
             strstr(cleared, "id=" LTE_CFG_DEFAULT_ID "\n") != nullptr &&
             strstr(cleared, "token=" LTE_CFG_DEFAULT_TOKEN "\n") != nullptr &&
             strstr(cleared, "url=") == nullptr && strstr(cleared, "apn=x\n") != nullptr &&
             strstr(cleared, "interval=60\n") != nullptr && strstr(cleared, "enroll=") == nullptr);

  const char* dups = "id=aaa\nid=bbb\ntoken=t1\ntoken=t2\nenroll=abcdefghijklmnopqrst\nurl=u\n";
  expect("unenroll one id and token", lteCfgUnenrollText(dups, cleared, sizeof(cleared)) > 0);
  int idN = 0, tokN = 0;
  for (const char* p = cleared; (p = strstr(p, "id=")) != nullptr; p++) idN++;
  for (const char* p = cleared; (p = strstr(p, "token=")) != nullptr; p++) tokN++;
  expect("unenroll drops later id token", idN == 1 && tokN == 1 && strstr(cleared, "id=aaa") == nullptr &&
                                              strstr(cleared, "url=") == nullptr &&
                                              strstr(cleared, "enroll=") == nullptr);
  expect("simdet off", lteCfgScan("simdet=off\n", &s) && s.saw_simdet && strcmp(s.simdet, "off") == 0);
  expect("simdet on", lteCfgScan("simdet=on\r\n", &s) && s.saw_simdet && strcmp(s.simdet, "on") == 0);
  expect("simdet auto", lteCfgScan("simdet=auto\n", &s) && s.saw_simdet && strcmp(s.simdet, "auto") == 0);
  expect("simdet junk is auto", lteCfgScan("simdet=maybe\n", &s) && s.saw_simdet &&
                                    strcmp(s.simdet, "auto") == 0 && s.other == 0);
  expect("simdet missing defaults", lteCfgScan("mode=off\n", &s) && !s.saw_simdet &&
                                        strcmp(s.simdet, "auto") == 0);
  expect("simdet omitted until seen",
         lteCfgScan("mode=off\n", &s) && lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 &&
             strstr(roundb, "simdet=") == nullptr);
  s.saw_simdet = true;
  memcpy(s.simdet, "off", 4);
  expect("simdet written when seen", lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 &&
                                        strstr(roundb, "simdet=off\n") != nullptr &&
                                        lteCfgScan(roundb, &s) && s.saw_simdet &&
                                        strcmp(s.simdet, "off") == 0);
  expect("unenroll tiny", lteCfgUnenrollText(enrolled, cleared, 8) < 0);
  expect("unenroll null", lteCfgUnenrollText(nullptr, cleared, sizeof(cleared)) < 0 &&
                              lteCfgUnenrollText(enrolled, nullptr, 8) < 0);

  expect("saved interval stays", lteCfgScan("interval=3600\n", &s) && s.saw_interval && s.interval == 3600u);
  expect("missing interval is 24h", lteCfgScan("mode=periodic\nurl=https://b.example\n", &s) && !s.saw_interval &&
                                         s.interval == LTE_CFG_DEFAULT_INTERVAL && s.mode == LteCfgMode::Periodic);
  expect("empty is periodic 24h", lteCfgScan("", &s) && s.mode == LteCfgMode::Periodic && !s.saw_mode &&
                                       !s.saw_interval && s.interval == 86400u && s.push_on == 1 &&
                                       s.push_port == LTE_CFG_DEFAULT_PUSH_PORT && !s.saw_push);
  expect("default push omitted", lteCfgScan("", &s) && lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 &&
                                     strstr(roundb, "push") == nullptr && strstr(roundb, "interval=") == nullptr);
  expect("push off saved", lteCfgScan("push=off\npush_port=4100\n", &s) && s.saw_push && s.push_on == 0 &&
                               s.saw_push_port && s.push_port == 4100 &&
                               lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 &&
                               strstr(roundb, "push=off\n") != nullptr &&
                               strstr(roundb, "push_port=4100\n") != nullptr);
  expect("push on default omitted", lteCfgScan("push=on\npush_port=4010\n", &s) && s.push_on == 1 &&
                                        s.push_port == 4010 && lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 &&
                                        strstr(roundb, "push=") == nullptr &&
                                        strstr(roundb, "push_port=") == nullptr);
  expect("old cfg still loads", lteCfgScan(kOld, &s) && s.saw_interval && s.interval == 3600u &&
                                    s.push_on == 1 && !s.saw_push);

  expect("stored example url ignored",
         lteCfgScan("url=https://example.com\nid=repeater-1\n", &s) && s.url[0] == 0 &&
             strcmp(s.id, "repeater-1") == 0);
  expect("stored url not re-saved",
         lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 && strstr(roundb, "url=") == nullptr &&
             strstr(roundb, "id=repeater-1\n") != nullptr);
  s.url[0] = 'x';
  s.url[1] = 0;
  expect("format never emits url even if scan struct has one",
         lteCfgFormat(&s, roundb, sizeof(roundb)) > 0 && strstr(roundb, "url=") == nullptr);

  if (gFail) {
    printf("FAIL test_lte_cfg %d\n", gFail);
    return 1;
  }
  printf("PASS test_lte_cfg\n");
  return 0;
}
