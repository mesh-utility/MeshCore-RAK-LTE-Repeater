// Native checks for OtaManifest. No Arduino. Args: <manifest> <pub-file-or-hex>
#include "OtaManifest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int gFail = 0;

static void expect(const char* name, int ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) gFail++;
}

static int read_all(const char* path, char* buf, size_t cap) {
  FILE* f = fopen(path, "rb");
  if (!f) return -1;
  size_t n = fread(buf, 1, cap - 1, f);
  fclose(f);
  buf[n] = 0;
  return (int)n;
}

static int load_pub(const char* spec, uint8_t pub[32]) {
  char buf[256];
  buf[0] = 0;
  if (strlen(spec) == 64) {
    snprintf(buf, sizeof(buf), "%s", spec);
  } else if (read_all(spec, buf, sizeof(buf)) < 0) {
    return 0;
  }
  char hex[80];
  size_t n = 0;
  for (size_t i = 0; buf[i] && n + 1 < sizeof(hex); i++) {
    if (buf[i] == ' ' || buf[i] == '\n' || buf[i] == '\r' || buf[i] == '\t') continue;
    hex[n++] = buf[i];
  }
  hex[n] = 0;
  return otaHexToBytes(hex, pub, 32);
}

static int verify_text(const char* text, const uint8_t pub[32]) {
  OtaManifest m;
  const char* why = 0;
  if (!otaManifestParse(text, strlen(text), &m, &why)) return 0;
  return otaManifestVerify(&m, pub) ? 1 : 0;
}

static int replace_val(const char* text, const char* key, const char* neu, char* out, size_t cap) {
  char prefix[48];
  snprintf(prefix, sizeof(prefix), "%s=", key);
  const char* p = strstr(text, prefix);
  if (!p) return 0;
  const char* nl = strchr(p, '\n');
  if (!nl) nl = p + strlen(p);
  size_t head = (size_t)(p - text);
  size_t tail = strlen(nl);
  size_t need = head + strlen(prefix) + strlen(neu) + tail + 1;
  if (need > cap) return 0;
  memcpy(out, text, head);
  size_t n = head;
  memcpy(out + n, prefix, strlen(prefix));
  n += strlen(prefix);
  memcpy(out + n, neu, strlen(neu));
  n += strlen(neu);
  memcpy(out + n, nl, tail + 1);
  return 1;
}

static int drop_sig(const char* text, char* out, size_t cap) {
  size_t n = 0;
  const char* p = text;
  while (*p) {
    const char* nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    int is_sig = (len >= 4 && memcmp(p, "sig=", 4) == 0);
    if (!is_sig) {
      if (n + len + 2 >= cap) return 0;
      memcpy(out + n, p, len);
      n += len;
      out[n++] = '\n';
    }
    if (!nl) break;
    p = nl + 1;
  }
  out[n] = 0;
  return 1;
}

static int reorder_crlf_comment(const char* text, char* out, size_t cap) {
  const char* keys[] = {"url", "sha256", "build", "board", "version", "size", "seq", "next_pub", "sig"};
  size_t n = 0;
  const char* c1 = "# still signed\r\n";
  if (n + strlen(c1) >= cap) return 0;
  memcpy(out + n, c1, strlen(c1));
  n += strlen(c1);
  for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
    char prefix[48];
    snprintf(prefix, sizeof(prefix), "%s=", keys[k]);
    const char* p = strstr(text, prefix);
    if (!p) continue;
    const char* nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    if (len && p[len - 1] == '\r') len--;
    if (n + len + 3 >= cap) return 0;
    memcpy(out + n, p, len);
    n += len;
    out[n++] = '\r';
    out[n++] = '\n';
  }
  const char* c2 = "# trailing\r\n";
  if (n + strlen(c2) >= cap) return 0;
  memcpy(out + n, c2, strlen(c2));
  n += strlen(c2);
  out[n] = 0;
  return 1;
}

static void one_hex(char* s) {
  for (size_t i = 0; s[i]; i++) {
    if ((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')) {
      s[i] = (s[i] == 'a') ? 'b' : 'a';
      return;
    }
  }
}

int main(int argc, char** argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: test_ota_manifest <manifest> <pub>\n");
    return 2;
  }
  char text[2048];
  if (read_all(argv[1], text, sizeof(text)) < 0) {
    fprintf(stderr, "cannot read manifest\n");
    return 2;
  }
  uint8_t pub[32];
  if (!load_pub(argv[2], pub)) {
    fprintf(stderr, "bad public key\n");
    return 2;
  }

  OtaManifest m;
  const char* why = 0;
  int parsed = otaManifestParse(text, strlen(text), &m, &why);
  expect("a signature accepted", parsed && otaManifestVerify(&m, pub));

  char canon[512];
  size_t cn = otaManifestCanonical(&m, canon, sizeof(canon));
  expect("a canonical built", cn > 0 && strncmp(canon, "rak-lte-ota-v1\n", 15) == 0);
  if (cn) {
    fputs("CANON ", stdout);
    fwrite(canon, 1, cn, stdout);
  }

  struct {
    const char* name;
    const char* key;
  } fields[] = {
      {"b size", "size"},     {"b sha256", "sha256"}, {"b url", "url"},
      {"b version", "version"}, {"b build", "build"}, {"b board", "board"},
  };
  for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
    char edited[2048];
    char neu[240];
    const char* p = strstr(text, fields[i].key);
    int ok = 0;
    if (p && replace_val(text, fields[i].key, "placeholder", edited, sizeof(edited))) {
      // Build a still-parseable but different value from the original line.
      const char* eq = strchr(p, '=');
      const char* nl = eq ? strchr(eq, '\n') : 0;
      if (eq && nl && (size_t)(nl - eq - 1) < sizeof(neu)) {
        size_t vn = (size_t)(nl - eq - 1);
        memcpy(neu, eq + 1, vn);
        neu[vn] = 0;
        if (strcmp(fields[i].key, "size") == 0) {
          unsigned long v = strtoul(neu, 0, 10);
          snprintf(neu, sizeof(neu), "%lu", v + 1);
        } else if (strcmp(fields[i].key, "sha256") == 0) {
          one_hex(neu);
        } else if (vn + 2 < sizeof(neu)) {
          neu[vn] = 'x';
          neu[vn + 1] = 0;
        }
        ok = replace_val(text, fields[i].key, neu, edited, sizeof(edited));
      }
    }
    expect(fields[i].name, ok && !verify_text(edited, pub));
  }

  char nosig[2048];
  expect("c sig removed", drop_sig(text, nosig, sizeof(nosig)) && !verify_text(nosig, pub));

  uint8_t wrong[32];
  memcpy(wrong, pub, 32);
  wrong[0] ^= 0x01;
  expect("d wrong public key", !verify_text(text, wrong));

  char messy[2048];
  expect("e reorder crlf comment",
         reorder_crlf_comment(text, messy, sizeof(messy)) && verify_text(messy, pub));

  uint32_t sz = 0;
  uint16_t xr = 0;
  int q = otaParseQfupl("+QFUPL: 487780,ea26", &sz, &xr);
  expect("f qfupl 487780 ea26", q && sz == 487780u && xr == 0xea26);

  uint8_t b2[2];
  uint8_t b32[32];
  memset(b32, 0x5a, sizeof(b32));
  int edges = 1;
  edges = edges && otaHexToBytes("ea26", b2, 2) && b2[0] == 0xea && b2[1] == 0x26;
  edges = edges && otaHexToBytes("EA", b2, 1) && b2[0] == 0xEA;
  edges = edges && otaHexToBytes("", b2, 0);
  edges = edges && !otaHexToBytes("ea2", b2, 2);
  edges = edges && !otaHexToBytes("ea26", b2, 1);
  edges = edges && !otaHexToBytes("zz", b2, 1);
  edges = edges && !otaHexToBytes(0, b2, 1);
  edges = edges && !otaHexToBytes("aa", 0, 1);
  edges = edges && !otaHexToBytes(" aa", b2, 1);
  char hex64[65];
  memset(hex64, 'a', 64);
  hex64[64] = 0;
  uint8_t out32[32];
  edges = edges && otaHexToBytes(hex64, out32, 32);
  for (int i = 0; i < 32; i++) {
    if (out32[i] != 0xaa) edges = 0;
  }
  // failure must not clobber a previous buffer when the length is wrong
  memset(b32, 0x5a, sizeof(b32));
  edges = edges && !otaHexToBytes("zz", b32, 1) && b32[0] == 0x5a;
  expect("g hex edges", edges);

  uint32_t zsz = 1;
  uint16_t zxr = 1;
  expect("f qfupl rejects junk", !otaParseQfupl("+QFUPL: 12", &zsz, &zxr) && zsz == 1 && zxr == 1);
  expect("f qfupl rejects empty", !otaParseQfupl("", &zsz, &zxr));

  expect("h seq newer", otaSeqClassify(true, 10, 4) == OTA_SEQ_NEWER &&
                            otaSeqAllowsApply(OTA_SEQ_NEWER, false, true));
  expect("h seq same refused", otaSeqClassify(true, 4, 4) == OTA_SEQ_SAME &&
                                   !otaSeqAllowsApply(OTA_SEQ_SAME, true, false));
  expect("h seq older needs force", otaSeqClassify(true, 3, 4) == OTA_SEQ_OLDER &&
                                        !otaSeqAllowsApply(OTA_SEQ_OLDER, false, false) &&
                                        otaSeqAllowsApply(OTA_SEQ_OLDER, true, false) &&
                                        !otaSeqAllowsApply(OTA_SEQ_OLDER, true, true));
  expect("h seq absent", otaSeqClassify(false, 0, 4) == OTA_SEQ_ABSENT &&
                             !otaSeqAllowsApply(OTA_SEQ_ABSENT, false, false) &&
                             !otaSeqAllowsApply(OTA_SEQ_ABSENT, false, true) &&
                             otaSeqAllowsApply(OTA_SEQ_ABSENT, true, false));

  int seq_in_canon = (strstr(canon, "seq=") != 0);
  expect("h loaded manifest seq flag", m.have_seq ? seq_in_canon : !seq_in_canon);
  if (m.have_seq) {
    char edited[2048];
    char neu[32];
    snprintf(neu, sizeof(neu), "%lu", (unsigned long)(m.seq + 1));
    expect("h seq tamper", replace_val(text, "seq", neu, edited, sizeof(edited)) && !verify_text(edited, pub));
  }
  if (m.have_next_pub) {
    char edited[2048];
    char neu[80];
    snprintf(neu, sizeof(neu), "%s", m.next_pub);
    neu[0] = (neu[0] == 'a') ? 'b' : 'a';
    expect("h next_pub tamper",
           replace_val(text, "next_pub", neu, edited, sizeof(edited)) && !verify_text(edited, pub));
    expect("h next_pub in canonical", strstr(canon, "next_pub=") != 0);
  } else {
    expect("h next_pub absent from canonical", strstr(canon, "next_pub=") == 0);
  }

  const char* noseq =
      "board=RAK_4631_repeater_lte\n"
      "version=1\n"
      "build=abcdef01\n"
      "size=8192\n"
      "sha256=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
      "url=https://example.com/fw.bin\n";
  OtaManifest bare;
  const char* why2 = 0;
  int bare_ok = otaManifestParse(noseq, strlen(noseq), &bare, &why2);
  char bare_can[640];
  size_t bn = bare_ok ? otaManifestCanonical(&bare, bare_can, sizeof(bare_can)) : 0;
  expect("h no seq parses and canonical omits seq",
         bare_ok && !bare.have_seq && !bare.have_next_pub && bn > 0 && strstr(bare_can, "seq=") == 0 &&
             strstr(bare_can, "next_pub=") == 0 &&
             strstr(bare_can, "url=https://example.com/fw.bin\n") != 0);

  char with_np[800];
  {
    char np[65];
    memset(np, 0, sizeof(np));
    for (int i = 0; i < 64; i++) np[i] = (i & 1) ? 'b' : 'a';
    snprintf(with_np, sizeof(with_np),
             "board=RAK_4631_repeater_lte\nversion=1\nbuild=abcdef01\nsize=8192\n"
             "sha256=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
             "url=https://example.com/fw.bin\nnext_pub=%s\n",
             np);
    OtaManifest npm;
    const char* why_np = 0;
    int np_ok = otaManifestParse(with_np, strlen(with_np), &npm, &why_np);
    char np_can[640];
    size_t nn = np_ok ? otaManifestCanonical(&npm, np_can, sizeof(np_can)) : 0;
    int order = 0;
    if (nn) {
      const char* u = strstr(np_can, "url=");
      const char* p = strstr(np_can, "next_pub=");
      order = u && p && u < p && !npm.have_seq;
    }
    expect("h next_pub parses after url", np_ok && npm.have_next_pub && order && strstr(np_can, np) != 0);
  }
  const char* badnp =
      "board=RAK_4631_repeater_lte\nversion=1\nbuild=abcdef01\nsize=8192\n"
      "sha256=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
      "url=https://example.com/fw.bin\nnext_pub=zz\n";
  OtaManifest badnp_m;
  const char* why_np2 = 0;
  expect("h next_pub rejected",
         !otaManifestParse(badnp, strlen(badnp), &badnp_m, &why_np2) && why_np2 &&
             strcmp(why_np2, "next_pub") == 0);

  const char* badseq =
      "board=RAK_4631_repeater_lte\nversion=1\nbuild=abcdef01\nsize=8192\n"
      "sha256=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
      "url=https://example.com/fw.bin\nseq=4294967296\n";
  OtaManifest bad;
  const char* why3 = 0;
  expect("h seq overflow", !otaManifestParse(badseq, strlen(badseq), &bad, &why3) && why3 && strcmp(why3, "seq") == 0);

  return gFail ? 1 : 0;
}
