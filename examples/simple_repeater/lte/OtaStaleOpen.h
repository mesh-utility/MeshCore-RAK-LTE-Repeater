#pragma once

// Beta.3 rolling fix. Pure C++11. No Arduino. Host-tested (tools/rak-lte/test_ota_staleopen.cpp).
//
// After a flash the modem stays powered and can still hold the OTA image open:
//   AT+QFOPEN?  ->  +QFOPEN: "ota.bin",1,2
// A later AT+QFDEL of that file then opens for write as "ufs open" and the update fails.
// otaStaleOpenHandles() reads that listing and returns the handles whose file name is
// the image file, so the caller can AT+QFCLOSE them. Other open files are never returned.
// A "UFS:" prefix on either name is ignored. Nothing parsed means nothing to close.

#include <stddef.h>
#include <string.h>

static inline bool otaStaleNameEq(const char* a, size_t an, const char* b) {
  if (an >= 4 && (a[0] == 'U' || a[0] == 'u') && (a[1] == 'F' || a[1] == 'f') &&
      (a[2] == 'S' || a[2] == 's') && a[3] == ':') {
    a += 4;
    an -= 4;
  }
  if ((b[0] == 'U' || b[0] == 'u') && (b[1] == 'F' || b[1] == 'f') &&
      (b[2] == 'S' || b[2] == 's') && b[3] == ':') {
    b += 4;
  }
  return an > 0 && strlen(b) == an && strncmp(a, b, an) == 0;
}

// Fills out[0..cap) with handles (0..65535) of open files named `file`. Returns the count.
static inline int otaStaleOpenHandles(const char* resp, const char* file, int* out, int cap) {
  int n = 0;
  if (!resp || !file || !file[0] || !out || cap <= 0) return 0;
  const char* p = resp;
  while (n < cap && (p = strstr(p, "+QFOPEN:")) != nullptr) {
    p += 8;
    while (*p == ' ') p++;
    if (*p != '"') continue;
    const char* name = ++p;
    while (*p && *p != '"' && *p != '\r' && *p != '\n') p++;
    if (*p != '"') continue;
    size_t nl = (size_t)(p - name);
    p++;
    if (*p != ',') continue;
    p++;
    while (*p == ' ') p++;
    if (*p < '0' || *p > '9') continue;
    long h = 0;
    while (*p >= '0' && *p <= '9' && h <= 65535) h = h * 10 + (*p++ - '0');
    if (h > 65535) continue;
    if (otaStaleNameEq(name, nl, file)) out[n++] = (int)h;
  }
  return n;
}
