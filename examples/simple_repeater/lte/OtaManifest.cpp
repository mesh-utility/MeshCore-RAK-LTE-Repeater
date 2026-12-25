#include "OtaManifest.h"

#include <ed_25519.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint32_t kMinExclusive = 4096u;
static const uint32_t kMaxSize = 0xC7000u;

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool otaHexToBytes(const char* hex, uint8_t* out, size_t n) {
  if (n == 0) return true;
  if (!hex || !out) return false;
  for (size_t i = 0; i < n; i++) {
    if (hexNibble(hex[i * 2]) < 0 || hexNibble(hex[i * 2 + 1]) < 0) return false;
  }
  if (hex[n * 2] != 0) return false;
  for (size_t i = 0; i < n; i++) {
    int hi = hexNibble(hex[i * 2]);
    int lo = hexNibble(hex[i * 2 + 1]);
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

static void setWhy(const char** why, const char* s) {
  if (why) *why = s;
}

static bool copyTok(char* dst, size_t cap, const char* s, size_t n) {
  if (!dst || n + 1 > cap) return false;
  if (n) memcpy(dst, s, n);
  dst[n] = 0;
  return true;
}

static bool hexLower(const char* s, size_t n, char* dst, size_t dstCap) {
  if (n + 1 > dstCap) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
    if (hexNibble(c) < 0) return false;
    dst[i] = c;
  }
  dst[n] = 0;
  return true;
}

static bool urlOk(const char* u) {
  if (!u || strncmp(u, "https://", 8) != 0) return false;
  size_t n = strlen(u);
  if (n < 12 || n > 255) return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)u[i];
    if (c <= 32 || c >= 127 || c == '"') return false;
  }
  return true;
}

static bool parseU32Strict(const char* s, uint32_t* out) {
  if (!s || !s[0]) return false;
  uint32_t v = 0;
  for (const char* c = s; *c; c++) {
    if (*c < '0' || *c > '9') return false;
    uint32_t d = (uint32_t)(*c - '0');
    if (v > 429496729u || (v == 429496729u && d > 5)) return false;
    v = v * 10u + d;
  }
  *out = v;
  return true;
}


// "d<n>_..." with n = 2..OTA_DELTA_MAX: returns n - 2, else -1.
static int extraKeyIndex(const char* key) {
  if (!key || key[0] != 'd' || key[1] < '2' || key[1] > '0' + OTA_DELTA_MAX || key[2] != '_') return -1;
  return key[1] - '2';
}

static bool extraFileOk(const char* s) {
  size_t n = strlen(s);
  if (n < 7 || n > 120) return false;
  if (strcmp(s + n - 6, ".delta") != 0) return false;
  if (s[0] == '.') return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-';
    if (!ok) return false;
  }
  return strstr(s, "..") == nullptr;
}

bool otaManifestParse(const char* text, size_t len, OtaManifest* out, const char** why) {
  setWhy(why, "manifest");
  if (!text || !out) return false;
  memset(out, 0, sizeof(*out));
  bool gotB = false, gotV = false, gotS = false, gotH = false, gotU = false;
  bool gotDFS = false, gotDFH = false, gotDS = false, gotDH = false, gotDU = false;
  bool deltaBad = false;
  bool extraBad[OTA_DELTA_MAX - 1] = {false};
  uint8_t extraGot[OTA_DELTA_MAX - 1] = {0};  // bit per field: 1 from_size, 2 from_sha, 4 size, 8 sha, 16 loc, 32 sig
  size_t i = 0;
  while (i < len) {
    size_t start = i;
    while (i < len && text[i] != '\n') i++;
    size_t end = i;
    if (i < len && text[i] == '\n') i++;
    if (end > start && text[end - 1] == '\r') end--;
    while (start < end && (text[start] == ' ' || text[start] == '\t')) start++;
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t')) end--;
    if (start >= end || text[start] == '#') continue;
    size_t eq = start;
    while (eq < end && text[eq] != '=') eq++;
    if (eq >= end) continue;
    size_t keyEnd = eq;
    while (keyEnd > start && (text[keyEnd - 1] == ' ' || text[keyEnd - 1] == '\t')) keyEnd--;
    size_t val = eq + 1;
    while (val < end && (text[val] == ' ' || text[val] == '\t')) val++;
    char key[24];
    if (keyEnd < start || keyEnd - start >= sizeof(key)) continue;
    memcpy(key, text + start, keyEnd - start);
    key[keyEnd - start] = 0;
    const char* vs = text + val;
    size_t vn = end - val;
    char tmp[300];
    if (vn >= sizeof(tmp)) {
      if (strcmp(key, "url") == 0) {
        setWhy(why, "url");
        return false;
      }
      if (strcmp(key, "sig") == 0) {
        setWhy(why, "sig");
        return false;
      }
      if (strcmp(key, "board") == 0 || strcmp(key, "version") == 0 || strcmp(key, "build") == 0 ||
          strcmp(key, "sha256") == 0 || strcmp(key, "seq") == 0 || strcmp(key, "next_pub") == 0) {
        setWhy(why, strcmp(key, "sha256") == 0 ? "sha" : key);
        return false;
      }
      if (strncmp(key, "delta_", 6) == 0) deltaBad = true;
      {
        int xi = extraKeyIndex(key);
        if (xi >= 0) extraBad[xi] = true;
      }
      continue;
    }
    memcpy(tmp, vs, vn);
    tmp[vn] = 0;
    if (strcmp(key, "board") == 0) {
      if (tmp[0] == 0 || !copyTok(out->board, sizeof(out->board), tmp, strlen(tmp))) {
        setWhy(why, "board");
        return false;
      }
      gotB = true;
    } else if (strcmp(key, "version") == 0) {
      size_t n = strlen(tmp);
      if (n == 0 || n > 31 || !copyTok(out->version, sizeof(out->version), tmp, n)) {
        setWhy(why, "version");
        return false;
      }
      gotV = true;
    } else if (strcmp(key, "build") == 0) {
      size_t n = strlen(tmp);
      if (n > 23 || !copyTok(out->build, sizeof(out->build), tmp, n)) {
        setWhy(why, "build");
        return false;
      }
    } else if (strcmp(key, "size") == 0) {
      char* e = nullptr;
      unsigned long v = strtoul(tmp, &e, 10);
      if (e == tmp || (e && *e) || v > 0xFFFFFFFFul) {
        setWhy(why, "size");
        return false;
      }
      out->size = (uint32_t)v;
      gotS = true;
    } else if (strcmp(key, "sha256") == 0) {
      if (!hexLower(tmp, strlen(tmp), out->sha_hex, sizeof(out->sha_hex)) || strlen(out->sha_hex) != 64 ||
          !otaHexToBytes(out->sha_hex, out->sha256, 32)) {
        setWhy(why, "sha");
        return false;
      }
      gotH = true;
    } else if (strcmp(key, "url") == 0) {
      if (!copyTok(out->url, sizeof(out->url), tmp, strlen(tmp)) || !urlOk(out->url)) {
        setWhy(why, "url");
        return false;
      }
      gotU = true;
    } else if (strcmp(key, "seq") == 0) {
      uint32_t v = 0;
      if (!parseU32Strict(tmp, &v)) {
        setWhy(why, "seq");
        return false;
      }
      out->seq = v;
      out->have_seq = true;
    } else if (strcmp(key, "next_pub") == 0) {
      char hex[65];
      if (!hexLower(tmp, strlen(tmp), hex, sizeof(hex)) || strlen(hex) != 64) {
        setWhy(why, "next_pub");
        return false;
      }
      uint8_t raw[32];
      if (!otaHexToBytes(hex, raw, 32) || !copyTok(out->next_pub, sizeof(out->next_pub), hex, 64)) {
        setWhy(why, "next_pub");
        return false;
      }
      out->have_next_pub = true;
    } else if (strcmp(key, "sig") == 0) {
      uint8_t sig[64];
      if (strlen(tmp) != 128 || !otaHexToBytes(tmp, sig, 64)) {
        setWhy(why, "sig");
        return false;
      }
      memcpy(out->sig, sig, 64);
      out->have_sig = true;
    } else if (strcmp(key, "delta_from_size") == 0) {
      uint32_t v = 0;
      if (!parseU32Strict(tmp, &v) || v <= kMinExclusive || v > kMaxSize) {
        deltaBad = true;
      } else {
        out->delta_from_size = v;
        gotDFS = true;
      }
    } else if (strcmp(key, "delta_from_sha256") == 0) {
      if (!hexLower(tmp, strlen(tmp), out->delta_from_sha_hex, sizeof(out->delta_from_sha_hex)) ||
          strlen(out->delta_from_sha_hex) != 64 ||
          !otaHexToBytes(out->delta_from_sha_hex, out->delta_from_sha256, 32)) {
        deltaBad = true;
      } else {
        gotDFH = true;
      }
    } else if (strcmp(key, "delta_size") == 0) {
      uint32_t v = 0;
      if (!parseU32Strict(tmp, &v) || v <= 16u || v > kMaxSize) {
        deltaBad = true;
      } else {
        out->delta_size = v;
        gotDS = true;
      }
    } else if (strcmp(key, "delta_sha256") == 0) {
      if (!hexLower(tmp, strlen(tmp), out->delta_sha_hex, sizeof(out->delta_sha_hex)) ||
          strlen(out->delta_sha_hex) != 64 ||
          !otaHexToBytes(out->delta_sha_hex, out->delta_sha256, 32)) {
        deltaBad = true;
      } else {
        gotDH = true;
      }
    } else if (strcmp(key, "delta_url") == 0) {
      if (!copyTok(out->delta_url, sizeof(out->delta_url), tmp, strlen(tmp)) || !urlOk(out->delta_url)) {
        deltaBad = true;
      } else {
        gotDU = true;
      }
    } else if (extraKeyIndex(key) >= 0) {
      int xi = extraKeyIndex(key);
      OtaDeltaEntry* e = &out->extra[xi];
      const char* f = key + 3;
      e->index = (uint8_t)(xi + 2);
      if (strcmp(f, "from_size") == 0) {
        uint32_t v = 0;
        if (!parseU32Strict(tmp, &v) || v <= kMinExclusive || v > kMaxSize) extraBad[xi] = true;
        else { e->from_size = v; extraGot[xi] |= 1; }
      } else if (strcmp(f, "from_sha256") == 0) {
        if (!hexLower(tmp, strlen(tmp), e->from_sha_hex, sizeof(e->from_sha_hex)) || strlen(e->from_sha_hex) != 64 ||
            !otaHexToBytes(e->from_sha_hex, e->from_sha256, 32)) extraBad[xi] = true;
        else extraGot[xi] |= 2;
      } else if (strcmp(f, "size") == 0) {
        uint32_t v = 0;
        if (!parseU32Strict(tmp, &v) || v <= 16u || v > kMaxSize) extraBad[xi] = true;
        else { e->size = v; extraGot[xi] |= 4; }
      } else if (strcmp(f, "sha256") == 0) {
        if (!hexLower(tmp, strlen(tmp), e->sha_hex, sizeof(e->sha_hex)) || strlen(e->sha_hex) != 64 ||
            !otaHexToBytes(e->sha_hex, e->sha256, 32)) extraBad[xi] = true;
        else extraGot[xi] |= 8;
      } else if (strcmp(f, "url") == 0) {
        if (urlOk(tmp)) {
          copyTok(e->loc, sizeof(e->loc), tmp, strlen(tmp));
          e->loc_is_url = true;
          extraGot[xi] |= 16;
        } else if (extraFileOk(tmp)) {
          copyTok(e->loc, sizeof(e->loc), tmp, strlen(tmp));
          e->loc_is_url = false;
          extraGot[xi] |= 16;
        } else {
          extraBad[xi] = true;
        }
      } else if (strcmp(f, "sig") == 0) {
        if (strlen(tmp) != 128 || !otaHexToBytes(tmp, e->sig, 64)) extraBad[xi] = true;
        else extraGot[xi] |= 32;
      }
      // Unknown d<n>_ fields are ignored, like other unknown keys.
    } else if (strcmp(key, "delta_sig") == 0) {
      uint8_t sig[64];
      if (strlen(tmp) != 128 || !otaHexToBytes(tmp, sig, 64)) {
        deltaBad = true;
      } else {
        memcpy(out->delta_sig, sig, 64);
        out->have_delta_sig = true;
      }
    }
  }
  if (!gotB || !gotV || !gotS || !gotH || !gotU) {
    setWhy(why, "manifest");
    return false;
  }
  if (out->size <= kMinExclusive || out->size > kMaxSize) {
    setWhy(why, "size");
    return false;
  }
  if (!deltaBad && gotDFS && gotDFH && gotDS && gotDH && gotDU) {
    out->have_delta = true;
  } else {
    out->have_delta = false;
    out->have_delta_sig = false;
  }
  out->extra_count = 0;
  for (int xi = 0; xi < OTA_DELTA_MAX - 1; xi++) {
    OtaDeltaEntry* e = &out->extra[xi];
    e->index = (uint8_t)(xi + 2);
    e->present = !extraBad[xi] && extraGot[xi] == 63;
    if (e->present) out->extra_count++;
  }
  setWhy(why, nullptr);
  return true;
}

size_t otaManifestCanonical(const OtaManifest* m, char* out, size_t cap) {
  if (!m || !out || cap == 0) return 0;
  out[0] = 0;
  int n = snprintf(out, cap,
                   "rak-lte-ota-v1\n"
                   "board=%s\n"
                   "version=%s\n"
                   "build=%s\n"
                   "size=%lu\n"
                   "sha256=%s\n"
                   "url=%s\n",
                   m->board, m->version, m->build, (unsigned long)m->size, m->sha_hex, m->url);
  if (n < 0 || (size_t)n >= cap) {
    out[0] = 0;
    return 0;
  }
  if (m->have_seq) {
    int mseq = snprintf(out + n, cap - (size_t)n, "seq=%lu\n", (unsigned long)m->seq);
    if (mseq < 0 || (size_t)mseq >= cap - (size_t)n) {
      out[0] = 0;
      return 0;
    }
    n += mseq;
  }
  if (m->have_next_pub) {
    int mp = snprintf(out + n, cap - (size_t)n, "next_pub=%s\n", m->next_pub);
    if (mp < 0 || (size_t)mp >= cap - (size_t)n) {
      out[0] = 0;
      return 0;
    }
    n += mp;
  }
  return (size_t)n;
}

size_t otaManifestDeltaCanonical(const OtaManifest* m, char* out, size_t cap) {
  if (!m || !out || cap == 0 || !m->have_delta) return 0;
  out[0] = 0;
  int n = snprintf(out, cap,
                   "rak-lte-ota-delta-v1\n"
                   "board=%s\n"
                   "version=%s\n"
                   "build=%s\n"
                   "size=%lu\n"
                   "sha256=%s\n",
                   m->board, m->version, m->build, (unsigned long)m->size, m->sha_hex);
  if (n < 0 || (size_t)n >= cap) {
    out[0] = 0;
    return 0;
  }
  if (m->have_seq) {
    int mseq = snprintf(out + n, cap - (size_t)n, "seq=%lu\n", (unsigned long)m->seq);
    if (mseq < 0 || (size_t)mseq >= cap - (size_t)n) {
      out[0] = 0;
      return 0;
    }
    n += mseq;
  }
  int md = snprintf(out + n, cap - (size_t)n,
                    "delta_from_size=%lu\n"
                    "delta_from_sha256=%s\n"
                    "delta_size=%lu\n"
                    "delta_sha256=%s\n"
                    "delta_url=%s\n",
                    (unsigned long)m->delta_from_size, m->delta_from_sha_hex,
                    (unsigned long)m->delta_size, m->delta_sha_hex, m->delta_url);
  if (md < 0 || (size_t)md >= cap - (size_t)n) {
    out[0] = 0;
    return 0;
  }
  n += md;
  return (size_t)n;
}

OtaSeqKind otaSeqClassify(bool haveSeq, uint32_t seq, uint32_t running) {
  if (!haveSeq) return OTA_SEQ_ABSENT;
  if (seq > running) return OTA_SEQ_NEWER;
  if (seq < running) return OTA_SEQ_OLDER;
  return OTA_SEQ_SAME;
}

bool otaSeqAllowsApply(OtaSeqKind kind, bool force, bool automatic) {
  if (kind == OTA_SEQ_SAME) return false;
  if (kind == OTA_SEQ_NEWER) return true;
  if (automatic) return false;
  return force;
}

bool otaManifestVerify(const OtaManifest* m, const uint8_t pub[32]) {
  if (!m || !pub || !m->have_sig) return false;
  char msg[640];
  size_t n = otaManifestCanonical(m, msg, sizeof(msg));
  if (n == 0) return false;
  return ed25519_verify(m->sig, (const unsigned char*)msg, n, pub) == 1;
}

bool otaManifestDeltaVerify(const OtaManifest* m, const uint8_t pub[32]) {
  if (!m || !pub || !m->have_delta || !m->have_delta_sig) return false;
  char msg[768];
  size_t n = otaManifestDeltaCanonical(m, msg, sizeof(msg));
  if (n == 0) return false;
  return ed25519_verify(m->delta_sig, (const unsigned char*)msg, n, pub) == 1;
}

bool otaParseQfupl(const char* line, uint32_t* size, uint16_t* xor16) {
  if (!line || !size || !xor16) return false;
  const char* p = strstr(line, "+QFUPL:");
  if (!p) return false;
  p += 7;
  while (*p == ' ' || *p == '\t') p++;
  char* e = nullptr;
  unsigned long sz = strtoul(p, &e, 10);
  if (e == p || *e != ',' || sz > 0xFFFFFFFFul) return false;
  p = e + 1;
  while (*p == ' ' || *p == '\t') p++;
  if (*p == '0' && (p[1] == 'x' || p[1] == 'X')) return false;
  unsigned long cs = strtoul(p, &e, 16);
  if (e == p || cs > 0xFFFFul) return false;
  while (*e == ' ' || *e == '\t' || *e == '\r' || *e == '\n') e++;
  if (*e != 0) return false;
  *size = (uint32_t)sz;
  *xor16 = (uint16_t)cs;
  return true;
}

size_t otaManifestExtraDeltaCanonical(const OtaManifest* m, const OtaDeltaEntry* e, char* out, size_t cap) {
  if (!m || !e || !out || cap == 0 || !e->present) return 0;
  out[0] = 0;
  int n = snprintf(out, cap,
                   "rak-lte-ota-delta-v2\n"
                   "board=%s\n"
                   "version=%s\n"
                   "build=%s\n"
                   "size=%lu\n"
                   "sha256=%s\n",
                   m->board, m->version, m->build, (unsigned long)m->size, m->sha_hex);
  if (n < 0 || (size_t)n >= cap) {
    out[0] = 0;
    return 0;
  }
  if (m->have_seq) {
    int mseq = snprintf(out + n, cap - (size_t)n, "seq=%lu\n", (unsigned long)m->seq);
    if (mseq < 0 || (size_t)mseq >= cap - (size_t)n) {
      out[0] = 0;
      return 0;
    }
    n += mseq;
  }
  int md = snprintf(out + n, cap - (size_t)n,
                    "index=%u\n"
                    "delta_from_size=%lu\n"
                    "delta_from_sha256=%s\n"
                    "delta_size=%lu\n"
                    "delta_sha256=%s\n"
                    "delta_url=%s\n",
                    (unsigned)e->index, (unsigned long)e->from_size, e->from_sha_hex,
                    (unsigned long)e->size, e->sha_hex, e->loc);
  if (md < 0 || (size_t)md >= cap - (size_t)n) {
    out[0] = 0;
    return 0;
  }
  return (size_t)(n + md);
}

bool otaManifestExtraDeltaVerify(const OtaManifest* m, const OtaDeltaEntry* e, const uint8_t pub[32]) {
  if (!m || !e || !pub || !e->present) return false;
  char msg[896];
  size_t n = otaManifestExtraDeltaCanonical(m, e, msg, sizeof(msg));
  if (n == 0) return false;
  return ed25519_verify(m ? e->sig : e->sig, (const unsigned char*)msg, n, pub) == 1;
}

bool otaManifestV2Url(const char* url, char* out, size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = 0;
  if (!url) return false;
  static const char kLegacy[] = "/rak-lte.manifest";
  static const char kV2[] = "/rak-lte.v2.manifest";
  size_t n = strlen(url);
  size_t ln = sizeof(kLegacy) - 1;
  if (n <= ln || strcmp(url + n - ln, kLegacy) != 0) return false;
  size_t v2n = sizeof(kV2) - 1;
  size_t total = n - ln + v2n;
  if (total + 1 > cap || total > 255) return false;
  memcpy(out, url, n - ln);
  memcpy(out + n - ln, kV2, v2n + 1);
  return urlOk(out);
}

bool otaDeltaResolveLoc(const char* manifestUrl, const OtaDeltaEntry* e, char* out, size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = 0;
  if (!e || !e->present) return false;
  if (e->loc_is_url) {
    if (!copyTok(out, cap, e->loc, strlen(e->loc))) return false;
    return urlOk(out);
  }
  if (!manifestUrl || !extraFileOk(e->loc)) return false;
  const char* slash = strrchr(manifestUrl, '/');
  if (!slash || slash < manifestUrl + 8) return false;  // need a path after "https://"
  size_t dir = (size_t)(slash - manifestUrl) + 1;
  size_t fn = strlen(e->loc);
  if (dir + fn + 1 > cap) return false;
  memcpy(out, manifestUrl, dir);
  memcpy(out + dir, e->loc, fn + 1);
  return urlOk(out);
}
