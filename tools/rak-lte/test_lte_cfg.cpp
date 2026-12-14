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

  if (gFail) {
    printf("FAIL test_lte_cfg %d\n", gFail);
    return 1;
  }
  printf("PASS test_lte_cfg\n");
  return 0;
}
