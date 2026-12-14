#include "RemoteCmd.h"

#include <stdlib.h>
#include <string.h>

static bool eq(const char* s, const char* lit) {
  return s && strcmp(s, lit) == 0;
}

static bool prefixedNumber(const char* s, const char* prefix, unsigned long lo, unsigned long hi,
                           int minDigits, int maxDigits) {
  if (!s || !prefix) return false;
  size_t n = strlen(prefix);
  if (strncmp(s, prefix, n) != 0) return false;
  const char* v = s + n;
  size_t d = strlen(v);
  if (d == 0 || (int)d < minDigits || (int)d > maxDigits) return false;
  for (size_t i = 0; i < d; i++) {
    if (v[i] < '0' || v[i] > '9') return false;
  }
  char* end = nullptr;
  unsigned long x = strtoul(v, &end, 10);
  if (!end || end == v || *end) return false;
  return x >= lo && x <= hi;
}

bool remoteCmdAllowed(const char* cmd) {
  if (!cmd || !cmd[0]) return false;
  // Any control byte, including newline injection, fails the exact match below.
  if (eq(cmd, "cli lte update check")) return true;
  if (eq(cmd, "cli lte update start")) return true;
  if (eq(cmd, "cli lte status")) return true;
  if (eq(cmd, "cli lte update status")) return true;
  if (eq(cmd, "cli get lte")) return true;
  if (eq(cmd, "cli set lte.ota.auto on")) return true;
  if (eq(cmd, "cli set lte.ota.auto off")) return true;
  if (prefixedNumber(cmd, "cli set lte.ota.check ", 1, 720, 1, 3)) return true;
  if (eq(cmd, "cli set lte.gps on")) return true;
  if (eq(cmd, "cli set lte.gps off")) return true;
  if (prefixedNumber(cmd, "cli set lte.gps.interval ", 0, 168, 1, 3)) return true;
  if (eq(cmd, "cli set lte.gps.mesh off")) return true;
  if (eq(cmd, "cli set lte.gps.mesh coarse")) return true;
  if (prefixedNumber(cmd, "checkin_interval ", 60, 604800, 2, 6)) return true;
  if (eq(cmd, "reboot")) return true;
  if (eq(cmd, "locate") || eq(cmd, "gps") || eq(cmd, "loc")) return true;
  // lte.token is never accepted remotely (no portal token rotation); USB serial or mesh admin only.
  // lte unenroll is not on this list. USB serial and mesh admin only; the dashboard stays refused.
  // lte simdet and set lte.simdet are the same: serial or mesh admin only, never the portal.
  // lte modem reset is serial or mesh admin only. It is not a dashboard command.
  // lte.cmdpoll was removed; it is unknown and stays refused here.
  return false;
}

static void copyCap(char* dst, size_t cap, const char* src, size_t n) {
  if (!dst || cap == 0) return;
  if (!src) n = 0;
  if (n >= cap) n = cap - 1;
  if (n) memcpy(dst, src, n);
  dst[n] = 0;
}

int lteParseCommandLines(const char* body, LteCmdLine* out, int maxN) {
  if (!body || !out || maxN <= 0) return 0;
  int nout = 0;
  const char* p = body;
  while (*p && nout < maxN) {
    char line[160];
    int n = 0;
    bool trunc = false;
    while (*p && *p != '\n') {
      if (*p != '\r') {
        if (n < (int)sizeof(line) - 1) line[n++] = *p;
        else trunc = true;
      }
      p++;
    }
    if (*p == '\n') p++;
    line[n] = 0;
    // A truncated line is dropped whole so the tail cannot become a command.
    if (trunc) continue;
    if (line[0] == 0 || line[0] == '+' || line[0] == '{') continue;
    if (strncmp(line, "OK", 2) == 0) continue;
    if (strncmp(line, "CONNECT", 7) == 0) continue;
    if (strncmp(line, "HTTP/", 5) == 0) continue;
    char* tab = strchr(line, '\t');
    if (!tab || tab == line) continue;
    *tab = 0;
    if (tab[1] == 0) continue;
    copyCap(out[nout].id, sizeof(out[nout].id), line, strlen(line));
    copyCap(out[nout].text, sizeof(out[nout].text), tab + 1, strlen(tab + 1));
    if (out[nout].id[0] && out[nout].text[0]) nout++;
  }
  return nout;
}
