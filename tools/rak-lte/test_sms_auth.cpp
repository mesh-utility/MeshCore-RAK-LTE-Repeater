// Host checks for HMAC-SHA512 SMS commands. No Arduino.
#include "SmsAuth.h"

#include <stdio.h>
#include <string.h>

static int gFail = 0;

static void expect(const char* name, int ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) gFail++;
}

static int check(const char* body, const char* key, uint32_t last, SmsAuthResult* out) {
  return smsAuthCheck(body, key, key ? strlen(key) : 0, last, out) ? 1 : 0;
}

int main() {
  const char* key = "0123456789abcdef";
  char mac[SMS_AUTH_MAC_HEX + 1];
  expect("mac built", smsAuthMac(key, strlen(key), "7", "update start", mac));

  char body[160];
  snprintf(body, sizeof(body), "rak 7 update start %s", mac);
  SmsAuthResult r;
  expect("valid accepted", check(body, key, 6, &r) && r.err == SMS_AUTH_OK && r.cmd == SMS_CMD_UPDATE_START &&
                              r.counter == 7);

  expect("replay rejected", !check(body, key, 7, &r) && r.err == SMS_AUTH_REPLAY);
  expect("lower counter rejected", !check(body, key, 8, &r) && r.err == SMS_AUTH_REPLAY);

  char bad[160];
  snprintf(bad, sizeof(bad), "rak 7 update start %s", mac);
  bad[strlen(bad) - 1] = (bad[strlen(bad) - 1] == 'a') ? 'b' : 'a';
  expect("wrong mac", !check(bad, key, 0, &r) && r.err == SMS_AUTH_MAC);

  const char* other = "fedcba9876543210";
  expect("wrong key", !check(body, other, 0, &r) && r.err == SMS_AUTH_MAC);

  snprintf(body, sizeof(body), "  RAK   8   UPDATE   CHECK   ");
  char mac2[SMS_AUTH_MAC_HEX + 1];
  expect("canon mac", smsAuthMac(key, strlen(key), "8", "update check", mac2));
  char mixed[180];
  snprintf(mixed, sizeof(mixed), "  RAK   8   UPDATE   CHECK   %s  ", mac2);
  expect("case and space", check(mixed, key, 7, &r) && r.err == SMS_AUTH_OK && r.cmd == SMS_CMD_UPDATE_CHECK &&
                              strcmp(r.cmd_text, "update check") == 0);

  snprintf(body, sizeof(body), "rak 9 no-such %s", mac);
  expect("unknown cmd", !check(body, key, 0, &r) && r.err == SMS_AUTH_CMD);

  expect("overflow digits", !check("rak 4294967296 update start " "0123456789abcdef", key, 0, &r) &&
                               r.err == SMS_AUTH_OVERFLOW);
  expect("overflow length", !check("rak 12345678901 update start 0123456789abcdef", key, 0, &r) &&
                               r.err == SMS_AUTH_OVERFLOW);

  char sat[80];
  snprintf(sat, sizeof(sat), "rak 1 loc %s", mac);
  expect("mac of loc", smsAuthMac(key, strlen(key), "4294967295", "loc", mac));
  snprintf(sat, sizeof(sat), "rak 4294967295 loc %s", mac);
  expect("max counter ok once", check(sat, key, 4294967294u, &r) && r.err == SMS_AUTH_OK && r.counter == 4294967295u);
  expect("saturated rejects next", !check(sat, key, 4294967295u, &r) && r.err == SMS_AUTH_REPLAY);

  char longb[200];
  memset(longb, 'a', 161);
  longb[161] = 0;
  memcpy(longb, "rak 1 loc ", 10);
  expect("long body", !check(longb, key, 0, &r) && r.err == SMS_AUTH_LONG);

  expect("short key", !smsAuthMac("short-key", 9, "1", "loc", mac));
  expect("empty key", !check(body, "", 0, &r) && (r.err == SMS_AUTH_KEY || r.err == SMS_AUTH_CMD || r.err == SMS_AUTH_FORMAT));

  expect("leading zeros stay in mac input", smsAuthMac(key, strlen(key), "007", "checkin", mac));
  char zbody[80];
  snprintf(zbody, sizeof(zbody), "rak 007 checkin %s", mac);
  expect("leading zeros accepted", check(zbody, key, 6, &r) && r.counter == 7 && r.cmd == SMS_CMD_CHECKIN);

  char upper[80];
  snprintf(upper, sizeof(upper), "rak 10 auto on %s", mac);
  expect("auto mac", smsAuthMac(key, strlen(key), "10", "auto on", mac));
  for (int i = 0; mac[i]; i++) {
    if (mac[i] >= 'a' && mac[i] <= 'f') upper[strlen("rak 10 auto on ")] = 0;
  }
  snprintf(upper, sizeof(upper), "rak 10 auto on ");
  size_t ul = strlen(upper);
  for (int i = 0; i < 16; i++) {
    char c = mac[i];
    if (c >= 'a' && c <= 'f') c = (char)(c - 'a' + 'A');
    upper[ul++] = c;
  }
  upper[ul] = 0;
  expect("mac hex case", check(upper, key, 9, &r) && r.cmd == SMS_CMD_AUTO_ON);

  expect("not rak", !check("hello 1 loc 0123456789abcdef", key, 0, &r) && r.err == SMS_AUTH_FORMAT);
  expect("auto off", smsAuthCmdText(SMS_CMD_AUTO_OFF) && strcmp(smsAuthCmdText(SMS_CMD_AUTO_OFF), "auto off") == 0);

  return gFail ? 1 : 0;
}
