#include "OtaStaleOpen.h"

#include <cstdio>

static int gFail = 0;

static void expect(const char* name, bool ok) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) gFail++;
}

int main() {
  int h[4];
  expect("observed line", otaStaleOpenHandles("\r\n+QFOPEN: \"ota.bin\",1,2\r\n\r\nOK\r\n", "ota.bin", h, 4) == 1 && h[0] == 1);
  expect("empty list", otaStaleOpenHandles("\r\nOK\r\n", "ota.bin", h, 4) == 0);
  expect("error text", otaStaleOpenHandles("\r\nERROR\r\n", "ota.bin", h, 4) == 0);
  expect("null", otaStaleOpenHandles(nullptr, "ota.bin", h, 4) == 0);
  expect("other file not closed", otaStaleOpenHandles("+QFOPEN: \"ota.sha\",2,2\r\nOK", "ota.bin", h, 4) == 0);
  expect("prefix name not matched", otaStaleOpenHandles("+QFOPEN: \"ota.bin.old\",2,2\r\nOK", "ota.bin", h, 4) == 0);
  expect("suffix name not matched", otaStaleOpenHandles("+QFOPEN: \"xota.bin\",2,2\r\nOK", "ota.bin", h, 4) == 0);
  int n = otaStaleOpenHandles("+QFOPEN: \"ca.pem\",0,2\r\n+QFOPEN: \"UFS:ota.bin\",3,2\r\n+QFOPEN: \"ota.bin\",7,1\r\nOK", "ota.bin", h, 4);
  expect("mixed list closes only image, UFS: prefix ok", n == 2 && h[0] == 3 && h[1] == 7);
  expect("file arg with UFS:", otaStaleOpenHandles("+QFOPEN: \"ota.bin\",1,2", "UFS:ota.bin", h, 4) == 1);
  expect("cap respected", otaStaleOpenHandles("+QFOPEN: \"ota.bin\",1,2\r\n+QFOPEN: \"ota.bin\",2,2", "ota.bin", h, 1) == 1);
  expect("bad handle ignored", otaStaleOpenHandles("+QFOPEN: \"ota.bin\",x,2\r\n+QFOPEN: \"ota.bin\",99999,2", "ota.bin", h, 4) == 0);
  std::printf("%s\n", gFail ? "FAILED" : "ALL PASS");
  return gFail ? 1 : 0;
}
