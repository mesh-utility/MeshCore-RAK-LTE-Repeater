// Host test for OtaFlashWay.h (delta/full suffix in "lte update status").
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../../examples/simple_repeater/lte/OtaFlashWay.h"

static int gFails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); gFails++; } } while (0)

static void roundtrip(uint8_t kind, uint32_t patch, const char* reason, const char* file, const char* base, const char* want) {
  OtaWay w;
  memset(&w, 0, sizeof(w));
  w.kind = kind;
  w.patch = patch;
  if (reason) snprintf(w.reason, sizeof(w.reason), "%s", reason);
  char text[40];
  CHECK(otaWayFormat(&w, text, sizeof(text)) > 0);
  CHECK(strcmp(text, file) == 0);
  OtaWay r;
  CHECK(otaWayParse(text, &r));
  CHECK(r.kind == kind);
  char ft[64];
  snprintf(ft, sizeof(ft), "%s", base);
  otaWayAppend(ft, sizeof(ft), &r);
  if (strcmp(ft, want) != 0) printf("  got '%s' want '%s'\n", ft, want);
  CHECK(strcmp(ft, want) == 0);
}

int main() {
  roundtrip(OTA_WAY_DELTA, 9139, nullptr, "D 9139\n", "ok 688204B", "ok 688204B delta 9139B");
  roundtrip(OTA_WAY_FULL, 0, nullptr, "F\n", "ok 688204B", "ok 688204B full");
  roundtrip(OTA_WAY_FALLBACK, 0, "base mismatch", "B base mismatch\n", "ok 688204B", "ok 688204B full (fb: base mismatch)");
  roundtrip(OTA_WAY_FALLBACK, 0, "rebuilt sha", "B rebuilt sha\n", "ok 688204B", "ok 688204B full (fb: rebuilt sha)");

  // Longest possible status line stays within the 159-char reply.
  {
    OtaWay w;
    memset(&w, 0, sizeof(w));
    w.kind = OTA_WAY_FALLBACK;
    otaWayCleanReason("a very long fallback reason text", w.reason, sizeof(w.reason));
    CHECK(strlen(w.reason) <= kOtaWayReasonMax);
    char ft[64] = "ok 688204B";
    otaWayAppend(ft, sizeof(ft), &w);
    char line[220];
    snprintf(line, sizeof(line), "%s | %.32s | %.12s %lu | flash %.44s | pub=%s | auto=%s", "downloading",
             "update: available 1.0.1-beta.1 (abcdef01)", "1.0.1-beta.1", 688204UL, ft, "override", "off");
    printf("longest with manifest: %zu: %s\n", strlen(line), line);
    CHECK(strlen(line) <= 159);
    snprintf(line, sizeof(line), "%s | %.40s | flash %.44s | pub=%s | auto=%s", "idle", "none", ft, "default", "off");
    printf("after reboot: %zu: %s\n", strlen(line), line);
    CHECK(strlen(line) <= 159);
  }

  // Failures and unknown records leave the text alone.
  {
    OtaWay w;
    CHECK(!otaWayParse("", &w) && w.kind == OTA_WAY_NONE);
    CHECK(!otaWayParse("X 1\n", &w));
    CHECK(!otaWayParse("D abc\n", &w));
    CHECK(!otaWayParse(nullptr, &w));
    char ft[64] = "dryrun fail p3 -> old app kept";
    w.kind = OTA_WAY_DELTA;
    w.patch = 5;
    otaWayAppend(ft, sizeof(ft), &w);
    CHECK(strcmp(ft, "dryrun fail p3 -> old app kept") == 0);
    char small[16] = "ok 688204B";
    w.kind = OTA_WAY_FALLBACK;
    snprintf(w.reason, sizeof(w.reason), "base mismatch");
    otaWayAppend(small, sizeof(small), &w);
    CHECK(strcmp(small, "ok 688204B") == 0);
    // '|' and control bytes are replaced
    otaWayCleanReason("a|b\tc", w.reason, sizeof(w.reason));
    CHECK(strcmp(w.reason, "a b c") == 0);
  }
  if (gFails) {
    printf("%d FAILED\n", gFails);
    return 1;
  }
  printf("PASS ota flash way\n");
  return 0;
}
