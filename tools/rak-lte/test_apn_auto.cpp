// Host test for APN auto-detect (ApnAuto.h) and the 1nce preset (CliParse.h).
#include <cassert>
#include <cstdio>
#include <cstring>
#include "ApnAuto.h"
#include "CliParse.h"

static int fails = 0;
static void expect(const char* name, bool ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) fails++;
}

// Synthetic ICCIDs only (not real SIMs).
int main() {
  char out[64];
  expect("auto word", lteApnIsAuto("auto") && lteApnIsAuto("AUTO") && lteApnIsAuto("Auto"));
  expect("unset is auto", lteApnIsAuto("") && lteApnIsAuto(nullptr));
  expect("saved old default hologram is auto", lteApnIsAuto("hologram"));
  expect("saved hologram + 1nce -> sensor.net", lteApnResolve("hologram", "8988220000000000001", out, sizeof(out)) == LTE_APN_ICCID && strcmp(out, "sensor.net") == 0);
  expect("saved hologram + hologram SIM -> hologram", lteApnResolve("hologram", "8946420000000000001", out, sizeof(out)) == LTE_APN_ICCID && strcmp(out, "hologram") == 0);
  expect("saved hologram + unknown -> network", lteApnResolve("hologram", "8901260000000000001", out, sizeof(out)) == LTE_APN_NETWORK && out[0] == 0);
  expect("saved other APN stays manual", lteApnResolve("simbase", "8988220000000000001", out, sizeof(out)) == LTE_APN_MANUAL && strcmp(out, "simbase") == 0);
  expect("similar saved APN stays manual", lteApnResolve("hologram.custom", "8988220000000000001", out, sizeof(out)) == LTE_APN_MANUAL && strcmp(out, "hologram.custom") == 0);
  expect("saved sensor.net is manual", !lteApnIsAuto("sensor.net"));

  expect("1nce 898822", strcmp(lteApnForIccid("8988220000000000001"), "sensor.net") == 0);
  expect("1nce 898828", strcmp(lteApnForIccid("8988280000000000001"), "sensor.net") == 0);
  expect("hologram G1 8944", strcmp(lteApnForIccid("8944500000000000001"), "hologram") == 0);
  expect("hologram G2 8935", strcmp(lteApnForIccid("8935000000000000001"), "hologram") == 0);
  expect("hologram G3 894642", strcmp(lteApnForIccid("8946420000000000001"), "hologram") == 0);
  expect("unknown prefix", strcmp(lteApnForIccid("8901260000000000001"), "") == 0);
  expect("no iccid", strcmp(lteApnForIccid(""), "") == 0 && strcmp(lteApnForIccid(nullptr), "") == 0);
  expect("short iccid", strcmp(lteApnForIccid("8988"), "") == 0);

  expect("auto + 1nce -> iccid", lteApnResolve("auto", "8988220000000000001", out, sizeof(out)) == LTE_APN_ICCID && strcmp(out, "sensor.net") == 0);
  expect("unset + hologram -> iccid", lteApnResolve("", "8946420000000000001", out, sizeof(out)) == LTE_APN_ICCID && strcmp(out, "hologram") == 0);
  expect("auto + unknown -> network", lteApnResolve("auto", "8901260000000000001", out, sizeof(out)) == LTE_APN_NETWORK && out[0] == 0);
  expect("auto + no iccid -> network", lteApnResolve("auto", "", out, sizeof(out)) == LTE_APN_NETWORK && out[0] == 0);
  expect("manual wins over iccid", lteApnResolve("custom.iot.apn", "8988220000000000001", out, sizeof(out)) == LTE_APN_MANUAL && strcmp(out, "custom.iot.apn") == 0);
  expect("manual custom", lteApnResolve("iot.1nce.net", "8946420000000000001", out, sizeof(out)) == LTE_APN_MANUAL && strcmp(out, "iot.1nce.net") == 0);
  expect("source names", strcmp(lteApnSrcName(LTE_APN_MANUAL), "manual") == 0 && strcmp(lteApnSrcName(LTE_APN_ICCID), "iccid") == 0 && strcmp(lteApnSrcName(LTE_APN_NETWORK), "network") == 0);

  char apn[48];
  expect("cgcontrdp quoted", lteParseContRdpApn("\r\n+CGCONTRDP: 1,5,\"sensor.net\",\"10.1.2.3.255.0.0.0\",\"\",\"8.8.8.8\"\r\n\r\nOK\r\n", apn, sizeof(apn)) && strcmp(apn, "sensor.net") == 0);
  expect("cgcontrdp mnc suffix", lteParseContRdpApn("+CGCONTRDP: 1,5,\"hologram.mnc410.mcc310.gprs\",\"10.0.0.1\"", apn, sizeof(apn)) && strcmp(apn, "hologram.mnc410.mcc310.gprs") == 0);
  expect("cgcontrdp unquoted", lteParseContRdpApn("+CGCONTRDP: 1,5,sensor.net,10.0.0.1", apn, sizeof(apn)) && strcmp(apn, "sensor.net") == 0);
  expect("cgcontrdp empty apn", !lteParseContRdpApn("+CGCONTRDP: 1,5,\"\",\"10.0.0.1\"", apn, sizeof(apn)));
  expect("cgcontrdp missing", !lteParseContRdpApn("OK", apn, sizeof(apn)) && apn[0] == 0);

  expect("preset 1nce -> sensor.net", strcmp(lteResolveApnPreset("1nce"), "sensor.net") == 0);
  expect("preset 1NCE -> sensor.net", strcmp(lteResolveApnPreset("1NCE"), "sensor.net") == 0);
  expect("preset auto", strcmp(lteResolveApnPreset("AUTO"), "auto") == 0);
  expect("preset hologram", strcmp(lteResolveApnPreset("hologram"), "hologram") == 0);
  expect("literal iot.1nce.net passthrough", strcmp(lteResolveApnPreset("iot.1nce.net"), "iot.1nce.net") == 0);
  printf(fails ? "FAILED %d\n" : "ALL PASS\n", fails);
  return fails ? 1 : 0;
}
