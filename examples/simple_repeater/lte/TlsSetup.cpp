#include "TlsSetup.h"

#include "CaBundle.h"

#include <stdio.h>
#include <string.h>

static int putCmd(char* out, int rows, int rowCap, int i, const char* s) {
  if (!out || i < 0 || i >= rows || rowCap < 8 || !s) return -1;
  size_t n = strlen(s);
  if (n + 1 > (size_t)rowCap) return -1;
  memcpy(out + (size_t)i * (size_t)rowCap, s, n + 1);
  return i + 1;
}

int tlsSslCommands(bool verify, int ctx, char* out, int rows, int rowCap) {
  if (ctx < 0 || ctx > 5) return 0;
  char line[96];
  int n = 0;
  int w;
  snprintf(line, sizeof(line), "AT+QSSLCFG=\"sslversion\",%d,4", ctx);
  w = putCmd(out, rows, rowCap, n, line);
  if (w < 0) return 0;
  n = w;
  snprintf(line, sizeof(line), "AT+QSSLCFG=\"ciphersuite\",%d,0xFFFF", ctx);
  w = putCmd(out, rows, rowCap, n, line);
  if (w < 0) return 0;
  n = w;
  snprintf(line, sizeof(line), "AT+QSSLCFG=\"seclevel\",%d,%d", ctx, verify ? 1 : 0);
  w = putCmd(out, rows, rowCap, n, line);
  if (w < 0) return 0;
  n = w;
  if (verify) {
    snprintf(line, sizeof(line), "AT+QSSLCFG=\"cacert\",%d,\"UFS:%s\"", ctx, TLS_CA_UFS_NAME);
    w = putCmd(out, rows, rowCap, n, line);
    if (w < 0) return 0;
    n = w;
  }
  snprintf(line, sizeof(line), "AT+QSSLCFG=\"ignorelocaltime\",%d,%d", ctx, verify ? 0 : 1);
  w = putCmd(out, rows, rowCap, n, line);
  if (w < 0) return 0;
  n = w;
  snprintf(line, sizeof(line), "AT+QSSLCFG=\"sni\",%d,1", ctx);
  w = putCmd(out, rows, rowCap, n, line);
  if (w < 0) return 0;
  return w;
}

int tlsVerifyHappyCommands(int ctx, char* out, int rows, int rowCap) {
  int n = 0;
  int w = putCmd(out, rows, rowCap, n, "AT+CTZU=1");
  if (w < 0) return 0;
  n = w;
  w = putCmd(out, rows, rowCap, n, "AT+QLTS=2");
  if (w < 0) return 0;
  n = w;
  char ssl[8][96];
  int sn = tlsSslCommands(true, ctx, &ssl[0][0], 8, 96);
  if (sn <= 0) return 0;
  for (int i = 0; i < sn; i++) {
    w = putCmd(out, rows, rowCap, n, ssl[i]);
    if (w < 0) return 0;
    n = w;
  }
  return n;
}

static bool readYear(const char* p, int* year, const char** end) {
  if (!p || p[0] < '0' || p[0] > '9') return false;
  int digits = 0;
  int v = 0;
  while (p[digits] >= '0' && p[digits] <= '9' && digits < 4) {
    v = v * 10 + (p[digits] - '0');
    digits++;
  }
  if (digits != 2 && digits != 4) return false;
  if (p[digits] != '/') return false;
  if (end) *end = p + digits;
  if (digits == 2) v += (v >= 80) ? 1900 : 2000;   // modem default "80/01/06" is 1980
  if (year) *year = v;
  return true;
}

bool tlsParseYear(const char* resp, int* year) {
  if (year) *year = 0;
  if (!resp) return false;
  const char* p = resp;
  while (*p) {
    if ((p[0] >= '0' && p[0] <= '9') && (p[1] >= '0' && p[1] <= '9')) {
      int y = 0;
      const char* end = nullptr;
      if (readYear(p, &y, &end)) {
        if (!(end[1] >= '0' && end[1] <= '9')) {
          p++;
          continue;
        }
        if (year) *year = y;
        return true;
      }
    }
    p++;
  }
  return false;
}

bool tlsYearOk(int year) { return year >= TLS_TIME_MIN_YEAR && year <= 2099; }

uint16_t tlsXor16(const uint8_t* data, size_t n) {
  unsigned x = 0;
  size_t i = 0;
  if (!data) return 0;
  while (i + 1 < n) {
    x ^= ((unsigned)data[i] << 8) | data[i + 1];
    i += 2;
  }
  if (i < n) x ^= (unsigned)data[i] << 8;
  return (uint16_t)(x & 0xFFFF);
}

const char* tlsCaPem() { return kCaBundlePem; }
size_t tlsCaLen() { return (size_t)kCaBundleLen; }
uint16_t tlsCaXor() { return (uint16_t)kCaBundleXor16; }

bool tlsCaMatches(uint32_t storedSize, uint16_t storedXor) {
  return storedSize == (uint32_t)kCaBundleLen && storedXor == (uint16_t)kCaBundleXor16 && storedSize > 0;
}

bool tlsParseQflstSize(const char* resp, uint32_t* size) {
  if (!resp || !size) return false;
  const char* p = strstr(resp, "+QFLST:");
  if (!p) return false;
  const char* comma = strrchr(p, ',');
  if (!comma) return false;
  const char* s = comma + 1;
  if (*s < '0' || *s > '9') return false;
  uint32_t v = 0;
  while (*s >= '0' && *s <= '9') {
    uint32_t d = (uint32_t)(*s - '0');
    if (v > 429496729u) return false;
    v = v * 10u + d;
    s++;
  }
  *size = v;
  return true;
}

bool tlsCaUploadCmd(char* out, size_t cap, uint32_t len) {
  if (!out || cap < 16) return false;
  int n = snprintf(out, cap, "AT+QFUPL=\"UFS:%s\",%lu,60", TLS_CA_UFS_NAME, (unsigned long)len);
  return n > 0 && (size_t)n < cap;
}

enum {
  PH_START = 0,
  PH_CTZU,
  PH_QLTS,
  PH_CCLK,
  PH_QFLST,
  PH_QFDEL,
  PH_QFUPL,
  PH_PEM,
  PH_SSL,
  PH_DONE,
  PH_FAIL
};

static void failDrive(TlsDrive* d, const char* why) {
  d->failed = true;
  d->send = TLS_SEND_DONE;
  d->ph = PH_FAIL;
  d->cmd[0] = 0;
  if (!why) why = "tls";
  size_t n = strlen(why);
  if (n >= sizeof(d->err)) n = sizeof(d->err) - 1;
  memcpy(d->err, why, n);
  d->err[n] = 0;
}

void tlsDriveInit(TlsDrive* d, bool verify, bool cfgMatch) {
  if (!d) return;
  memset(d, 0, sizeof(*d));
  d->verify = verify;
  d->cfg_match = cfgMatch;
  d->ph = PH_START;
  d->send = TLS_SEND_AT;
  char ssl[8][96];
  int sn = tlsSslCommands(verify, TLS_SSL_CTX, &ssl[0][0], 8, 96);
  d->ssl_n = (sn > 0 && sn < 16) ? (uint8_t)sn : 0;
  if (d->ssl_n == 0) failDrive(d, "tls: sslcfg");
}

bool tlsDriveNext(TlsDrive* d) {
  if (!d || d->failed) return false;
  d->wait_ms = 0;
  d->send = TLS_SEND_AT;
  d->cmd[0] = 0;
  if (d->ph == PH_START) {
    d->ph = d->verify ? PH_CTZU : PH_SSL;
  }
  if (d->ph == PH_CTZU) {
    memcpy(d->cmd, "AT+CTZU=1", 10);
    return true;
  }
  if (d->ph == PH_QLTS) {
    memcpy(d->cmd, "AT+QLTS=2", 10);
    return true;
  }
  if (d->ph == PH_CCLK) {
    memcpy(d->cmd, "AT+CCLK?", 9);
    return true;
  }
  if (d->ph == PH_QFLST) {
    snprintf(d->cmd, sizeof(d->cmd), "AT+QFLST=\"UFS:%s\"", TLS_CA_UFS_NAME);
    return true;
  }
  if (d->ph == PH_QFDEL) {
    snprintf(d->cmd, sizeof(d->cmd), "AT+QFDEL=\"UFS:%s\"", TLS_CA_UFS_NAME);
    return true;
  }
  if (d->ph == PH_QFUPL) {
    if (!tlsCaUploadCmd(d->cmd, sizeof(d->cmd), (uint32_t)tlsCaLen())) {
      failDrive(d, "tls: cacert");
      return false;
    }
    return true;
  }
  if (d->ph == PH_PEM) {
    d->send = TLS_SEND_PEM;
    d->cmd[0] = 0;
    return true;
  }
  if (d->ph == PH_SSL) {
    if (d->ssl_i >= d->ssl_n) {
      d->ph = PH_DONE;
      d->send = TLS_SEND_DONE;
      return false;
    }
    char ssl[8][96];
    int sn = tlsSslCommands(d->verify, TLS_SSL_CTX, &ssl[0][0], 8, 96);
    if (d->ssl_i >= sn) {
      failDrive(d, "tls: sslcfg");
      return false;
    }
    snprintf(d->cmd, sizeof(d->cmd), "%s", ssl[d->ssl_i]);
    return true;
  }
  d->send = TLS_SEND_DONE;
  return false;
}

static bool yearFrom(const char* resp) {
  int y = 0;
  if (!tlsParseYear(resp, &y)) return false;
  return tlsYearOk(y);
}

bool tlsDriveResult(TlsDrive* d, TlsRes res, const char* resp) {
  if (!d || d->failed) return false;
  d->wait_ms = 0;
  if (d->ph == PH_CTZU) {
    if (res != TLS_RES_OK) {
      failDrive(d, "tls: ctzu");
      return false;
    }
    d->ph = PH_QLTS;
    return true;
  }
  if (d->ph == PH_QLTS) {
    if (res == TLS_RES_OK && yearFrom(resp)) {
      d->ph = PH_QFLST;
      return true;
    }
    d->time_tries++;
    if (d->time_tries < 3) {
      d->wait_ms = 1000;
      return true;
    }
    d->ph = PH_CCLK;
    return true;
  }
  if (d->ph == PH_CCLK) {
    if (res == TLS_RES_OK && yearFrom(resp)) {
      d->ph = PH_QFLST;
      return true;
    }
    failDrive(d, "tls: no valid time");
    return false;
  }
  if (d->ph == PH_QFLST) {
    uint32_t sz = 0;
    bool have = (res == TLS_RES_OK) && tlsParseQflstSize(resp, &sz);
    if (have && sz == (uint32_t)tlsCaLen() && d->cfg_match) {
      d->ph = PH_SSL;
      return true;
    }
    if (have) d->ph = PH_QFDEL;
    else d->ph = PH_QFUPL;
    return true;
  }
  if (d->ph == PH_QFDEL) {
    // Missing file is fine. Any other error is also fine: QFUPL overwrites.
    d->ph = PH_QFUPL;
    return true;
  }
  if (d->ph == PH_QFUPL) {
    if (res != TLS_RES_CONNECT) {
      failDrive(d, "tls: cacert");
      return false;
    }
    d->ph = PH_PEM;
    return true;
  }
  if (d->ph == PH_PEM) {
    if (res != TLS_RES_OK || !resp) {
      failDrive(d, "tls: cacert");
      return false;
    }
    const char* p = strstr(resp, "+QFUPL:");
    if (!p) {
      failDrive(d, "tls: cacert");
      return false;
    }
    p += 7;
    while (*p == ' ') p++;
    uint32_t sz = 0;
    if (*p < '0' || *p > '9') {
      failDrive(d, "tls: cacert");
      return false;
    }
    while (*p >= '0' && *p <= '9') {
      sz = sz * 10u + (uint32_t)(*p - '0');
      p++;
    }
    if (*p != ',') {
      failDrive(d, "tls: cacert");
      return false;
    }
    p++;
    unsigned x = 0;
    int nd = 0;
    while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')) {
      unsigned nib = (*p <= '9') ? (unsigned)(*p - '0') : (unsigned)((*p | 32) - 'a' + 10);
      x = (x << 4) | nib;
      nd++;
      p++;
      if (nd > 4) break;
    }
    if (nd == 0 || sz != (uint32_t)tlsCaLen() || (uint16_t)x != tlsCaXor()) {
      failDrive(d, "tls: cacert");
      return false;
    }
    d->did_upload = true;
    d->ph = PH_SSL;
    return true;
  }
  if (d->ph == PH_SSL) {
    if (res != TLS_RES_OK) {
      failDrive(d, "tls: sslcfg");
      return false;
    }
    d->ssl_i++;
    if (d->ssl_i >= d->ssl_n) {
      d->ph = PH_DONE;
      d->send = TLS_SEND_DONE;
    }
    return true;
  }
  return false;
}
