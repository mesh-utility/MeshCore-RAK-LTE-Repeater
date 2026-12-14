// Host checks for location policy rounding and JSON fragments.

#include "LocPolicy.h"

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

static void expectDeg(const char* name, double deg, const char* want) {
  char buf[32];
  int n = lteLocFormatDeg(deg, buf, sizeof(buf));
  expect(name, n > 0 && strcmp(buf, want) == 0);
  if (!(n > 0 && strcmp(buf, want) == 0)) printf("  got [%s] want [%s]\n", buf, want);
}

int main() {
  LteLocPolicy p = LteLocPolicy::Precise;
  expect("parse hidden", lteLocParse("hidden", &p) && p == LteLocPolicy::Hidden);
  expect("parse none", lteLocParse("none", &p) && p == LteLocPolicy::Hidden && strcmp(lteLocName(p), "hidden") == 0);
  expect("parse coarse", lteLocParse("coarse", &p) && p == LteLocPolicy::Coarse && strcmp(lteLocName(p), "coarse") == 0);
  expect("parse exact", lteLocParse("exact", &p) && p == LteLocPolicy::Precise && strcmp(lteLocName(p), "precise") == 0);
  expect("parse precise", lteLocParse("precise", &p) && p == LteLocPolicy::Precise);
  expect("parse junk", !lteLocParse("nope", &p) && !lteLocParse("Hidden", &p) && !lteLocParse(nullptr, &p));

  expectDeg("1.005", 1.005, "1.01");
  expectDeg("-1.005", -1.005, "-1.01");
  expectDeg("1.004", 1.004, "1.00");
  expectDeg("0.005", 0.005, "0.01");
  expectDeg("-0.005", -0.005, "-0.01");
  expectDeg("1.015", 1.015, "1.02");
  expectDeg("37.125", 37.125, "37.13");
  expectDeg("-122.456", -122.456, "-122.46");
  expectDeg("122.454", 122.454, "122.45");
  expectDeg("0.004", 0.004, "0.00");
  expectDeg("-0.004", -0.004, "0.00");
  expectDeg("10.995", 10.995, "11.00");
  expectDeg("179.995", 179.995, "180.00");
  expectDeg("-0.0", -0.0, "0.00");

  char js[80];
  expect("hidden empty", lteLocCoordJson(LteLocPolicy::Hidden, 1.005, -2.5, js, sizeof(js)) == 0 && js[0] == 0);
  int n = lteLocCoordJson(LteLocPolicy::Coarse, 1.005, -122.456, js, sizeof(js));
  expect("coarse json", n > 0 && strcmp(js, "\"lat\":1.01,\"lon\":-122.46") == 0);
  n = lteLocCoordJson(LteLocPolicy::Precise, 1.25, -2.5, js, sizeof(js));
  expect("precise json", n > 0 && strcmp(js, "\"lat\":1.250000,\"lon\":-2.500000") == 0);
  expect("tiny buf", lteLocCoordJson(LteLocPolicy::Coarse, 1, 2, js, 4) < 0);
  expect("null", lteLocCoordJson(LteLocPolicy::Hidden, 0, 0, nullptr, 8) < 0);

  if (gFail) {
    printf("FAIL test_loc %d\n", gFail);
    return 1;
  }
  printf("PASS test_loc\n");
  return 0;
}
