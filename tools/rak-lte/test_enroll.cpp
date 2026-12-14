// Host checks for enrollment wire helpers. No Arduino.
// argv[1], when present, is the python hashlib first-16 for the known DEVICEID.

#include "EnrollWire.h"

#include <stdint.h>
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

static const char* kTok = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ1234567"; // 43

int main(int argc, char** argv) {
  expect("token length", strlen(kTok) == 43 && lteToken43(kTok));
  expect("token 42", !lteToken43("abcdefghijklmnopqrstuvwxyzABCDEFGHIJ123456"));
  expect("token 44", !lteToken43("abcdefghijklmnopqrstuvwxyzABCDEFGHIJ12345678"));
  expect("token plus", !lteToken43("abcdefghijklmnopqrstuvwxyzABCDEFGHIJ123456+"));
  expect("token null", !lteToken43(nullptr));

  expect("key 20", lteEnrollKeyOk("abcdefghijklmnopqrst"));
  expect("key 19", !lteEnrollKeyOk("abcdefghijklmnopqrs"));
  expect("key 64", lteEnrollKeyOk("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"));
  expect("key 65", !lteEnrollKeyOk("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-x"));
  expect("key space", !lteEnrollKeyOk("abcdefghijklmnopqrst "));
  expect("key null", !lteEnrollKeyOk(nullptr));

  expect("id ok", lteDeviceIdOk("a") && lteDeviceIdOk("ab12-cd") && lteDeviceIdOk("9abc"));
  expect("id lead hyphen", !lteDeviceIdOk("-abc"));
  expect("id upper", !lteDeviceIdOk("Abc"));
  expect("id empty", !lteDeviceIdOk("") && !lteDeviceIdOk(nullptr));
  char longId[40];
  memset(longId, 'a', 33);
  longId[33] = 0;
  expect("id 33", !lteDeviceIdOk(longId));
  longId[32] = 0;
  expect("id 32", lteDeviceIdOk(longId));

  uint8_t id8[8] = {0x78, 0x56, 0x34, 0x12, 0xf0, 0xde, 0xbc, 0x9a};
  char hw[17];
  lteHwId(id8, hw);
  expect("hw known", strcmp(hw, "8d08d11ca2193fe8") == 0);
  if (argc > 1) expect("hw matches python", strcmp(hw, argv[1]) == 0);
  uint8_t seq[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  lteHwId(seq, hw);
  expect("hw seq", strcmp(hw, "81efd94b53f3796f") == 0);
  uint8_t z[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  lteHwId(z, hw);
  expect("hw zero", strcmp(hw, "e3686c07032af650") == 0);
  lteHwId(nullptr, hw);
  expect("hw null", hw[0] == 0);

  char body[256];
  int n = lteBuildEnrollBody(body, sizeof(body), "63c29b9a12a4f16a", "89014103211118510720", "1.0.0-beta.1",
                             "abc12345");
  expect("body", n > 0 && strcmp(body, "hw=63c29b9a12a4f16a\niccid=89014103211118510720\nver=1.0.0-beta.1\nbuild=abc12345\n") == 0);
  n = lteBuildEnrollBody(body, sizeof(body), "63c29b9a12a4f16a", "", "1.0.0-beta.1", "abc");
  expect("body no iccid", n > 0 && strstr(body, "iccid=") == nullptr && strstr(body, "hw=63c29b9a12a4f16a\n") == body);
  expect("body tiny", lteBuildEnrollBody(body, 8, "63c29b9a12a4f16a", nullptr, "v", "b") < 0);

  char id[40];
  char tok[88];
  char good[160];
  snprintf(good, sizeof(good), "id=ab12-cd\ntoken=%s\n", kTok);
  expect("reply good", lteParseEnrollReply(good, id, sizeof(id), tok, sizeof(tok)) && strcmp(id, "ab12-cd") == 0 &&
                          strcmp(tok, kTok) == 0);
  snprintf(good, sizeof(good), "id=ab12-cd\r\ntoken=%s\r\n", kTok);
  expect("reply crlf", lteParseEnrollReply(good, id, sizeof(id), tok, sizeof(tok)) && strcmp(tok, kTok) == 0);
  snprintf(good, sizeof(good), "note=hello\nid=zz\nextra=1\ntoken=%s\nid=ab12-cd\n", kTok);
  expect("reply extra last id", lteParseEnrollReply(good, id, sizeof(id), tok, sizeof(tok)) && strcmp(id, "ab12-cd") == 0);
  expect("reply missing token", !lteParseEnrollReply("id=ab12-cd\n", id, sizeof(id), tok, sizeof(tok)));
  expect("reply bad id", !lteParseEnrollReply("id=-abc\ntoken=abcdefghijklmnopqrstuvwxyzABCDEFGHIJ1234567\n", id,
                                              sizeof(id), tok, sizeof(tok)));
  expect("reply 404 body", !lteParseEnrollReply("not found\n", id, sizeof(id), tok, sizeof(tok)));
  char http[400];
  snprintf(http, sizeof(http),
           "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n\r\nid=ab12-cd\r\ntoken=%s\r\n", kTok);
  expect("reply http wrap", lteParseEnrollReply(http, id, sizeof(id), tok, sizeof(tok)) && strcmp(id, "ab12-cd") == 0 &&
                               strcmp(tok, kTok) == 0);
  expect("reply http no blank", !lteParseEnrollReply("HTTP/1.1 200 OK\r\nid=ab12-cd\r\n", id, sizeof(id), tok, sizeof(tok)));
  expect("reply caps", !lteParseEnrollReply(good, id, 1, tok, sizeof(tok)) && !lteParseEnrollReply(good, id, sizeof(id), tok, 10));

  char iccid[24];
  expect("iccid F", lteParseIccid("+QCCID: 89014103211118510720F", iccid, sizeof(iccid)) &&
                        strcmp(iccid, "89014103211118510720") == 0);
  expect("iccid no F", lteParseIccid("\r\n+QCCID: 89014103211118510720\r\nOK\r\n", iccid, sizeof(iccid)) &&
                           strcmp(iccid, "89014103211118510720") == 0);
  expect("iccid lower f", lteParseIccid("CCID: 89014103211118510720f", iccid, sizeof(iccid)) &&
                             strcmp(iccid, "89014103211118510720") == 0);
  expect("iccid short", !lteParseIccid("+QCCID: 8901F", iccid, sizeof(iccid)));
  expect("iccid letters", !lteParseIccid("+QCCID: 8901410321111851072A", iccid, sizeof(iccid)));
  expect("iccid two F", !lteParseIccid("+QCCID: 89014103211118510720FF", iccid, sizeof(iccid)));
  expect("iccid missing", !lteParseIccid("OK\r\n", iccid, sizeof(iccid)));

  unsigned long tx = 0, rx = 0;
  expect("qgdcnt", lteParseQgdcnt("\r\n+QGDCNT: 12,34\r\nOK\r\n", &tx, &rx) && tx == 12 && rx == 34);
  expect("qgdcnt tight", lteParseQgdcnt("+QGDCNT:0,1", &tx, &rx) && tx == 0 && rx == 1);
  expect("qgdcnt bad", !lteParseQgdcnt("ERROR", &tx, &rx) && !lteParseQgdcnt("+QGDCNT: 1", &tx, &rx));

  expect("clear none", lteEnrollClearValue("none"));
  expect("clear dash", lteEnrollClearValue("-"));
  expect("clear word", lteEnrollClearValue("clear"));
  expect("clear empty", lteEnrollClearValue("") && lteEnrollClearValue(nullptr));
  expect("clear not a key", !lteEnrollClearValue("abcdefghijklmnopqrst"));
  expect("clear values are not keys", !lteEnrollKeyOk("none") && !lteEnrollKeyOk("-") && !lteEnrollKeyOk("clear") &&
                                          !lteEnrollKeyOk("") && !lteEnrollKeyOk(nullptr));
  expect("boot pending 10s", lteBootDelayMs(1) == 10000u);
  expect("boot otherwise 60s", lteBootDelayMs(0) == 60000u);
  expect("fast 0", lteEnrollFastDelayMs(0) == 30000u);
  expect("fast 1", lteEnrollFastDelayMs(1) == 60000u);
  expect("fast 2", lteEnrollFastDelayMs(2) == 120000u);
  expect("fast 3", lteEnrollFastDelayMs(3) == 300000u);
  expect("fast 4", lteEnrollFastDelayMs(4) == 300000u);
  expect("fast later", lteEnrollFastDelayMs(9) == 300000u && lteEnrollFastDelayMs(250) == 300000u);

  if (gFail) {
    printf("FAIL test_enroll %d\n", gFail);
    return 1;
  }
  printf("PASS test_enroll\n");
  return 0;
}
