#include "EnrollWire.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>

static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static const uint32_t kSha[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

static void shaBlock(uint32_t st[8], const uint8_t blk[64]) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) | ((uint32_t)blk[i * 4 + 2] << 8) |
           (uint32_t)blk[i * 4 + 3];
  }
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = st[0], b = st[1], c = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
  for (int i = 0; i < 64; i++) {
    uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t t1 = h + S1 + ch + kSha[i] + w[i];
    uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = S0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  st[0] += a;
  st[1] += b;
  st[2] += c;
  st[3] += d;
  st[4] += e;
  st[5] += f;
  st[6] += g;
  st[7] += h;
}

// One-shot SHA-256. Messages longer than 240 bytes are hashed as their first 240.
// Enrollment only hashes 8 bytes. The cap keeps the padding buffer off the heap.
static void sha256(const uint8_t* msg, size_t len, uint8_t out[32]) {
  uint32_t st[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  if (len > 240) len = 240;
  uint8_t buf[256];
  if (len && msg) memcpy(buf, msg, len);
  uint64_t bits = (uint64_t)len * 8ULL;
  buf[len] = 0x80;
  size_t n = len + 1;
  // n + pad lands on a 56-mod-64 boundary, then 8 length bytes.
  size_t pad = (n % 64 > 56) ? (64 - (n % 64) + 56) : (56 - (n % 64));
  memset(buf + n, 0, pad);
  n += pad;
  for (int i = 7; i >= 0; i--) buf[n++] = (uint8_t)((bits >> (i * 8)) & 0xff);
  for (size_t off = 0; off < n; off += 64) shaBlock(st, buf + off);
  for (int i = 0; i < 8; i++) {
    out[i * 4] = (uint8_t)(st[i] >> 24);
    out[i * 4 + 1] = (uint8_t)(st[i] >> 16);
    out[i * 4 + 2] = (uint8_t)(st[i] >> 8);
    out[i * 4 + 3] = (uint8_t)st[i];
  }
}

void lteHwId(const uint8_t deviceId[8], char out[17]) {
  if (!out) return;
  out[0] = 0;
  if (!deviceId) return;
  // Fixed prefix + DEVICEID (flasher/portal device-api.md: "SHA-256 over a fixed prefix and the
  // nRF52840 FICR DEVICEID"). The prefix keeps the raw chip id from being recoverable by a lookup.
  static const char kPrefix[] = "meshcore-lte-hw-v1:";
  uint8_t buf[sizeof(kPrefix) - 1 + 8];
  memcpy(buf, kPrefix, sizeof(kPrefix) - 1);
  memcpy(buf + sizeof(kPrefix) - 1, deviceId, 8);
  uint8_t dig[32];
  sha256(buf, sizeof(buf), dig);
  static const char* hexd = "0123456789abcdef";
  for (int i = 0; i < 8; i++) {
    out[i * 2] = hexd[dig[i] >> 4];
    out[i * 2 + 1] = hexd[dig[i] & 0x0f];
  }
  out[16] = 0;
}

static bool urlSafe(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool lteEnrollKeyOk(const char* s) {
  if (!s) return false;
  size_t n = strlen(s);
  if (n < 20 || n > 64) return false;
  for (size_t i = 0; i < n; i++) {
    if (!urlSafe(s[i])) return false;
  }
  return true;
}

bool lteDeviceIdOk(const char* s) {
  if (!s || !s[0]) return false;
  size_t n = strlen(s);
  if (n > 32) return false;
  char c0 = s[0];
  if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
  }
  return true;
}

bool lteToken43(const char* s) {
  if (!s) return false;
  if (strlen(s) != 43) return false;
  for (int i = 0; i < 43; i++) {
    if (!urlSafe(s[i])) return false;
  }
  return true;
}

static int appendField(char* dst, size_t cap, int used, const char* key, const char* val) {
  if (used < 0) return -1;
  if (!val) val = "";
  int n = snprintf(dst + used, cap - (size_t)used, "%s=%s\n", key, val);
  if (n < 0 || (size_t)used + (size_t)n >= cap) return -1;
  return used + n;
}

int lteBuildEnrollBody(char* dst, size_t cap, const char* hw, const char* iccid, const char* ver,
                       const char* build) {
  if (!dst || cap == 0) return -1;
  dst[0] = 0;
  int n = 0;
  n = appendField(dst, cap, n, "hw", hw ? hw : "");
  if (iccid && iccid[0]) n = appendField(dst, cap, n, "iccid", iccid);
  n = appendField(dst, cap, n, "ver", ver ? ver : "");
  n = appendField(dst, cap, n, "build", build ? build : "");
  return n;
}

static void copyCap(char* dst, size_t cap, const char* src, size_t n) {
  if (!dst || cap == 0) return;
  if (!src) n = 0;
  if (n >= cap) n = cap - 1;
  if (n) memcpy(dst, src, n);
  dst[n] = 0;
}

bool lteParseEnrollReply(const char* body, char* id, size_t idCap, char* token, size_t tokCap) {
  if (id && idCap) id[0] = 0;
  if (token && tokCap) token[0] = 0;
  if (!body || !id || idCap < 2 || !token || tokCap < 44) return false;
  const char* p = body;
  if (strncmp(p, "HTTP/", 5) == 0) {
    const char* blank = strstr(p, "\r\n\r\n");
    if (blank) p = blank + 4;
    else {
      blank = strstr(p, "\n\n");
      if (blank) p = blank + 2;
    }
  }
  char gotId[40];
  char gotTok[64];
  gotId[0] = 0;
  gotTok[0] = 0;
  while (*p) {
    const char* eol = p;
    while (*eol && *eol != '\n') eol++;
    size_t len = (size_t)(eol - p);
    if (len && p[len - 1] == '\r') len--;
    const char* eq = nullptr;
    for (size_t i = 0; i < len; i++) {
      if (p[i] == '=') {
        eq = p + i;
        break;
      }
    }
    if (eq && eq > p) {
      size_t kn = (size_t)(eq - p);
      const char* val = eq + 1;
      size_t vn = len - kn - 1;
      if (kn == 2 && p[0] == 'i' && p[1] == 'd') copyCap(gotId, sizeof(gotId), val, vn);
      else if (kn == 5 && strncmp(p, "token", 5) == 0) copyCap(gotTok, sizeof(gotTok), val, vn);
    }
    p = (*eol == '\n') ? eol + 1 : eol;
  }
  if (!lteDeviceIdOk(gotId) || !lteToken43(gotTok)) return false;
  copyCap(id, idCap, gotId, strlen(gotId));
  copyCap(token, tokCap, gotTok, strlen(gotTok));
  return true;
}

bool lteParseIccid(const char* text, char* out, size_t cap) {
  if (!text || !out || cap < 23) return false;
  out[0] = 0;
  const char* p = strstr(text, "QCCID:");
  if (!p) p = strstr(text, "CCID:");
  if (p) {
    const char* c = strchr(p, ':');
    p = c ? c + 1 : p;
  } else {
    p = text;
  }
  while (*p == ' ' || *p == '\t') p++;
  char tmp[32];
  size_t n = 0;
  while (*p && *p != ' ' && *p != '\r' && *p != '\n' && *p != ',' && n + 1 < sizeof(tmp)) tmp[n++] = *p++;
  tmp[n] = 0;
  if (n && (tmp[n - 1] == 'F' || tmp[n - 1] == 'f')) {
    tmp[--n] = 0;
  }
  if (n < 18 || n > 22) return false;
  for (size_t i = 0; i < n; i++) {
    if (tmp[i] < '0' || tmp[i] > '9') return false;
  }
  memcpy(out, tmp, n + 1);
  return true;
}

bool lteEnrollClearValue(const char* s) {
  if (!s || !s[0]) return true;
  return strcmp(s, "none") == 0 || strcmp(s, "-") == 0 || strcmp(s, "clear") == 0;
}

uint32_t lteBootDelayMs(int enrollPending) {
  return enrollPending ? 10000UL : 60000UL;
}

uint32_t lteEnrollFastDelayMs(unsigned fails) {
  static const uint32_t kDelays[] = {30000UL, 60000UL, 120000UL, 300000UL};
  if (fails >= 3) return 300000UL;
  return kDelays[fails];
}

bool lteParseQgdcnt(const char* text, unsigned long* tx, unsigned long* rx) {
  if (!text || !tx || !rx) return false;
  const char* p = strstr(text, "+QGDCNT:");
  if (!p) return false;
  unsigned long a = 0, b = 0;
  if (sscanf(p, "+QGDCNT: %lu,%lu", &a, &b) != 2) return false;
  *tx = a;
  *rx = b;
  return true;
}
