// Host test for OtaReport.h (status check-in "ota" field).
#include <stdio.h>
#include <string.h>

#include "OtaReport.h"

static int fails = 0;
static void expect(const char* name, const char* phase, const char* result, size_t cap, const char* want) {
  char out[128];
  memset(out, 'x', sizeof(out));
  size_t n = otaReportText(phase, result, out, cap);
  if (strcmp(out, want) != 0 || n != strlen(want)) {
    printf("FAIL ota report %s: got [%s] (%u) want [%s]\n", name, out, (unsigned)n, want);
    fails++;
  }
}

int main() {
  expect("boot", "idle", "none", 96, "");
  expect("null", nullptr, nullptr, 96, "");
  expect("empty", "", "", 96, "");
  expect("err", "err", "update: err pdp rebuild", 96, "err | update: err pdp rebuild");
  expect("aborted", "idle", "update: aborted", 96, "idle | update: aborted");
  expect("current", "idle", "update: current 1.0.0-beta.3 (7092aefb)", 96, "idle | update: current 1.0.0-beta.3 (7092aefb)");
  expect("phase only", "err", "none", 96, "err | none");
  expect("escape", "err", "a\"b\\c\nd\x01" "e\xc3", 96, "err | a b c d e ");
  expect("clip", "err", "update: err pdp rebuild", 12, "err | updat");
  expect("cap1", "err", "x", 1, "");
  char big[8];
  size_t n = otaReportText("err", "x", big, 0);
  if (n != 0) { printf("FAIL ota report cap0\n"); fails++; }
  if (fails) return 1;
  printf("ok ota report\n");
  return 0;
}
