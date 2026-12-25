// Host tests for multi-delta manifest parsing, selection, fallback and URL handling.
// Args: <v2 manifest> <legacy manifest> <pub file> <sha v1.0.0 hex> <sha beta.2 hex> <sha other hex>
#include "OtaManifest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int gFail = 0;
static void expect(const char* name, int ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) gFail++;
}

static int readAll(const char* path, char* buf, size_t cap) {
  FILE* f = fopen(path, "rb");
  if (!f) return -1;
  size_t n = fread(buf, 1, cap - 1, f);
  fclose(f);
  buf[n] = 0;
  return (int)n;
}

static int loadPub(const char* path, uint8_t pub[32]) {
  char buf[128];
  if (readAll(path, buf, sizeof(buf)) < 0) return 0;
  char hex[65];
  size_t n = 0;
  for (size_t i = 0; buf[i] && n < 64; i++) {
    if (buf[i] == '\n' || buf[i] == '\r' || buf[i] == ' ') continue;
    hex[n++] = buf[i];
  }
  hex[n] = 0;
  return n == 64 && otaHexToBytes(hex, pub, 32);
}

// Mirrors the firmware's multi-delta choice: legacy block first, then d2..; the first
// candidate whose base SHA-256 equals the running image and whose signature verifies.
// Returns slot (0 legacy, 1.. extra index) or -1 for full image. *why set on fallback.
enum { SLOT_NONE = -1 };
static int choose(const OtaManifest* m, const uint8_t running[32], const uint8_t pub[32], const char** why) {
  bool offered = false, sigBad = false;
  if (m->have_delta) {
    offered = true;
    if (memcmp(m->delta_from_sha256, running, 32) == 0) {
      if (m->have_delta_sig && otaManifestDeltaVerify(m, pub)) return 0;
      sigBad = true;
    }
  }
  for (int i = 0; i < OTA_DELTA_MAX - 1; i++) {
    const OtaDeltaEntry* e = &m->extra[i];
    if (!e->present) continue;
    offered = true;
    if (memcmp(e->from_sha256, running, 32) == 0) {
      if (otaManifestExtraDeltaVerify(m, e, pub)) return i + 1;
      sigBad = true;
    }
  }
  *why = !offered ? "full" : (sigBad ? "delta sig" : "base mismatch");
  return SLOT_NONE;
}

static uint8_t gPub[32];
static int slotFor(const OtaManifest* m, const uint8_t running[32]) {
  const char* fw = nullptr;
  return choose(m, running, gPub, &fw);
}

static void replaceLine(char* text, const char* key, const char* newLine) {
  char* p = strstr(text, key);
  if (!p) return;
  char* e = strchr(p, '\n');
  size_t oldLen = e ? (size_t)(e - p) : strlen(p);
  size_t newLen = strlen(newLine);
  memmove(p + newLen, p + oldLen, strlen(p + oldLen) + 1);
  memcpy(p, newLine, newLen);
}

int main(int argc, char** argv) {
  if (argc < 7) {
    fprintf(stderr, "usage: %s v2 legacy pub sha100 shab2 shaother\n", argv[0]);
    return 2;
  }
  static char v2[8192], legacy[8192], tmp[8192];
  int v2n = readAll(argv[1], v2, sizeof(v2));
  int lgn = readAll(argv[2], legacy, sizeof(legacy));
  uint8_t pub[32], s100[32], sb2[32], sother[32];
  if (v2n <= 0 || lgn <= 0 || !loadPub(argv[3], pub)) return 2;
  if (!otaHexToBytes(argv[4], s100, 32) || !otaHexToBytes(argv[5], sb2, 32) || !otaHexToBytes(argv[6], sother, 32)) return 2;

  expect("v2 manifest within 2048 bytes", v2n <= OTA_MANIFEST_MAX_BYTES);
  expect("legacy manifest under 1025 bytes", lgn < 1025);

  OtaManifest m;
  const char* why = nullptr;
  expect("v2 parses", otaManifestParse(v2, (size_t)v2n, &m, &why));
  expect("v2 manifest sig verifies", otaManifestVerify(&m, pub));
  expect("v2 has legacy delta block", m.have_delta && m.have_delta_sig);
  expect("v2 legacy delta sig verifies", otaManifestDeltaVerify(&m, pub));
  expect("v2 has one extra entry (d2)", m.extra_count == 1 && m.extra[0].present && m.extra[0].index == 2);
  expect("d2 sig verifies", otaManifestExtraDeltaVerify(&m, &m.extra[0], pub));
  expect("d2 locator is a bare file name", !m.extra[0].loc_is_url);

  const char* fw = nullptr;
  memcpy(gPub, pub, 32);
  {
    int a = slotFor(&m, sb2), b = slotFor(&m, s100);
    expect("running beta.2 finds a delta for its own base", a >= 0);
    expect("running v1.0.0 finds a delta for its own base", b >= 0);
    expect("the two bases map to different delta entries", a >= 0 && b >= 0 && a != b);
  }
  fw = nullptr;
  expect("unknown base falls back to full (base mismatch)", choose(&m, sother, pub, &fw) == SLOT_NONE && fw && strcmp(fw, "base mismatch") == 0);

  char url[256];
  const char* man = "https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/stable/rak-lte.manifest";
  expect("v2 url derived from channel url",
         otaManifestV2Url(man, url, sizeof(url)) &&
         strcmp(url, "https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/stable/rak-lte.v2.manifest") == 0);
  expect("custom url not ending in /rak-lte.manifest has no v2", !otaManifestV2Url("https://example.com/custom.txt", url, sizeof(url)));
  {
    char want[400];
    snprintf(want, sizeof(want), "https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/stable/%s", m.extra[0].loc);
    expect("d2 file resolves next to the manifest",
           otaDeltaResolveLoc(man, &m.extra[0], url, sizeof(url)) && strcmp(url, want) == 0);
  }

  // Legacy manifest (what old units fetch): parses, legacy delta is beta.2, no extras.
  OtaManifest lm;
  expect("legacy manifest parses", otaManifestParse(legacy, (size_t)lgn, &lm, &why));
  expect("legacy manifest sig verifies", otaManifestVerify(&lm, pub));
  expect("legacy manifest has no extra entries", lm.extra_count == 0);
  {
    int la = slotFor(&lm, sb2), lb = slotFor(&lm, s100);
    expect("legacy manifest offers exactly one delta base", (la == 0) != (lb == 0));
    fw = nullptr;
    int other = (la == 0) ? choose(&lm, s100, pub, &fw) : choose(&lm, sb2, pub, &fw);
    expect("legacy manifest: a base that does not match falls back to full", other == SLOT_NONE && fw && strcmp(fw, "base mismatch") == 0);
  }

  // Tampered d2 base hash: signature must fail, so v1.0.0 falls back instead of using it.
  snprintf(tmp, sizeof(tmp), "%s", v2);
  {
    char* p = strstr(tmp, "d2_from_sha256=");
    if (p) p[15] = (p[15] == 'a') ? 'b' : 'a';
  }
  OtaManifest tm;
  expect("tampered d2 still parses", otaManifestParse(tmp, strlen(tmp), &tm, &why));
  expect("tampered d2 sig rejected", !otaManifestExtraDeltaVerify(&tm, &tm.extra[0], pub));
  expect("tampered d2 does not break manifest sig", otaManifestVerify(&tm, pub));

  // Tampered d2 signature.
  snprintf(tmp, sizeof(tmp), "%s", v2);
  {
    char* p = strstr(tmp, "d2_sig=");
    if (p) p[7] = (p[7] == 'a') ? 'b' : 'a';
  }
  expect("tampered d2_sig parses", otaManifestParse(tmp, strlen(tmp), &tm, &why));
  expect("changed d2_sig rejected", !otaManifestExtraDeltaVerify(&tm, &tm.extra[0], pub));
  fw = nullptr;
  {
    // running v1.0.0 no longer matches the tampered base hash either; use original base match with bad sig:
  }

  // d2 moved to index d3 slot: signature binds the index, so it must fail.
  snprintf(tmp, sizeof(tmp), "%s", v2);
  for (char* p = strstr(tmp, "d2_"); p; p = strstr(p, "d2_")) p[1] = '3';
  expect("renumbered d2->d3 parses", otaManifestParse(tmp, strlen(tmp), &tm, &why));
  expect("renumbered entry lands in slot d3", tm.extra[1].present && !tm.extra[0].present);
  expect("renumbered entry sig rejected (index bound)", !otaManifestExtraDeltaVerify(&tm, &tm.extra[1], pub));

  // Malformed extra entry is dropped without touching the legacy block.
  snprintf(tmp, sizeof(tmp), "%s", v2);
  replaceLine(tmp, "d2_size=", "d2_size=abc");
  expect("malformed d2 parses", otaManifestParse(tmp, strlen(tmp), &tm, &why));
  expect("malformed d2 dropped", tm.extra_count == 0 && !tm.extra[0].present);
  expect("malformed d2 keeps legacy delta", tm.have_delta && otaManifestDeltaVerify(&tm, pub));

  // Path traversal in a bare file name is rejected.
  snprintf(tmp, sizeof(tmp), "%s", v2);
  replaceLine(tmp, "d2_url=", "d2_url=../evil.delta");
  expect("traversal d2 parses", otaManifestParse(tmp, strlen(tmp), &tm, &why));
  expect("traversal d2 dropped", !tm.extra[0].present);

  // Missing d2_sig drops the entry.
  snprintf(tmp, sizeof(tmp), "%s", v2);
  replaceLine(tmp, "d2_sig=", "#removed");
  expect("unsigned d2 parses", otaManifestParse(tmp, strlen(tmp), &tm, &why));
  expect("unsigned d2 dropped", !tm.extra[0].present);

  // Matching base whose signature is bad -> fallback "delta sig".
  snprintf(tmp, sizeof(tmp), "%s", v2);
  {
    char* p = strstr(tmp, "d2_sig=");
    if (p) p[8] = (p[8] == 'a') ? 'b' : 'a';
  }
  expect("bad d2 sig parses", otaManifestParse(tmp, strlen(tmp), &tm, &why));
  fw = nullptr;
  {
    const uint8_t* d2base = tm.extra[0].from_sha256;
    int otherSlot = memcmp(d2base, s100, 32) == 0 ? slotFor(&tm, sb2) : slotFor(&tm, s100);
    fw = nullptr;
    expect("base whose d2 sig is bad falls back (delta sig)",
           tm.extra[0].present && choose(&tm, d2base, pub, &fw) == SLOT_NONE && fw && strcmp(fw, "delta sig") == 0);
    expect("the other base still picks its own delta when d2 sig is bad", otherSlot >= 0);
  }

  printf(gFail ? "FAILED %d\n" : "ALL MULTIDELTA TESTS PASSED\n", gFail);
  return gFail ? 1 : 0;
}
