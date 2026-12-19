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

static bool inList(const char* s, const char* const* list) {
  for (int i = 0; list[i]; i++) {
    if (eq(s, list[i])) return true;
  }
  return false;
}

// Printable ASCII only, no leading or trailing space, no double space.
static bool cleanLine(const char* s, size_t maxLen) {
  if (!s || !s[0]) return false;
  size_t n = strlen(s);
  if (n > maxLen) return false;
  if (s[0] == ' ' || s[n - 1] == ' ') return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x20 || c > 0x7e) return false;
    if (c == ' ' && s[i + 1] == ' ') return false;
  }
  return true;
}

static bool allDigits(const char* s, int minD, int maxD) {
  if (!s) return false;
  int n = (int)strlen(s);
  if (n < minD || n > maxD) return false;
  for (int i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9') return false;
  }
  return true;
}

// Digits, '.', ',', and one leading '-': numbers and the radio tuple.
static bool numberish(const char* s, int maxLen) {
  if (!s || !s[0]) return false;
  int n = (int)strlen(s);
  if (n > maxLen) return false;
  bool digit = false;
  for (int i = 0; i < n; i++) {
    char c = s[i];
    if (c >= '0' && c <= '9') digit = true;
    else if (c == '.' || c == ',') continue;
    else if (c == '-' && i == 0) continue;
    else return false;
  }
  return digit;
}

static bool word(const char* s, int maxLen) {
  if (!s || !s[0]) return false;
  int n = (int)strlen(s);
  if (n > maxLen) return false;
  for (int i = 0; i < n; i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
  }
  return true;
}

// "key value": key must match exactly, value is what follows the single space.
static const char* afterKey(const char* s, const char* key) {
  size_t n = strlen(key);
  if (strncmp(s, key, n) != 0 || s[n] != ' ') return nullptr;
  return s + n + 1;
}

// Read-only and harmless commands, exact text.
static const char* const kCliExact[] = {
    "ver", "board", "clock", "neighbors", "stats-core", "stats-radio", "stats-packets",
    "advert", "advert.zerohop", "clear stats", "sensors", "sensors read", "i2c scan", "i2c sensors", "sensor list",
    "discover.neighbors", "powersaving", "lte status", "lte ver", "lte last", "lte help",
    "lte checkin", "lte update check", "lte update start", "lte update status", "lte update abort",
    "lte update clear", "lte ufs ls", "get lte", nullptr};

// get <key>: mesh and LTE settings that hold no secret and no position.
// Refused: prv.key, guest.password, ro.password, bridge.secret, lat, lon, acl,
// lte.url, lte.ota.url, lte.token, lte.enroll, lte.gps.last, lte.push, lte.push.port.
static const char* const kGetKeys[] = {
    "name", "radio", "tx", "af", "repeat", "advert.interval", "flood.advert.interval", "flood.max",
    "flood.max.advert", "flood.max.unscoped", "rxdelay", "txdelay", "direct.txdelay", "freq", "role",
    "public.key", "owner.info", "allow.read.only", "loop.detect", "extra.sf", "bootloader.ver",
    "pwrmgt.support", "pwrmgt.source", "pwrmgt.bootreason", "pwrmgt.bootmv", "multi.acks",
    "path.hash.mode", "dutycycle", "cad", "int.thresh", "agc.reset.interval", "radio.rxgain",
    "adc.multiplier", "advert.loc", "bridge.enabled", "bridge.type", "bridge.channel", "bridge.delay",
    "bridge.baud", "bridge.source", "lte.id", "lte.loc", "lte.apn", "lte.interval", "lte.minv",
    "lte.mode", "lte.tls", "lte.gps", "lte.gps.interval", "lte.gps.move", "lte.gps.mesh", "lte.gps.grid",
    "lte.clock.auto", "lte.timeout", "lte.idle", "lte.simdet", "lte.ota.channel", "lte.ota.minv",
    "lte.ota.pubkey", "lte.ota.auto", "lte.ota.check", "lte.ota.auto.hours", nullptr};

// set <key> <number>: radio and mesh tuning. The firmware still range-checks.
static const char* const kSetNum[] = {
    "tx", "af", "advert.interval", "flood.advert.interval", "flood.max", "flood.max.advert",
    "flood.max.unscoped", "rxdelay", "txdelay", "direct.txdelay", "radio", "freq", "extra.sf",
    "multi.acks", "path.hash.mode", "dutycycle", "int.thresh", "agc.reset.interval", nullptr};

// set <key> <word> (on/off and similar).
static const char* const kSetWord[] = {"repeat", "loop.detect", "cad", "radio.rxgain", nullptr};

static bool setAllowed(const char* kv) {
  const char* v = nullptr;
  for (int i = 0; kSetNum[i]; i++) {
    if ((v = afterKey(kv, kSetNum[i])) != nullptr) return numberish(v, 24);
  }
  for (int i = 0; kSetWord[i]; i++) {
    if ((v = afterKey(kv, kSetWord[i])) != nullptr) return word(v, 12);
  }
  if ((v = afterKey(kv, "name")) != nullptr) return strlen(v) >= 1 && strlen(v) <= 31;
  if ((v = afterKey(kv, "owner.info")) != nullptr) return strlen(v) >= 1 && strlen(v) <= 90;
  // LTE settings that do not touch the update key, URLs, TLS, APN, token, enroll key,
  // check-in mode, SIM detect, or push listener.
  if ((v = afterKey(kv, "lte.ota.auto")) != nullptr) return eq(v, "on") || eq(v, "off");
  if ((v = afterKey(kv, "lte.ota.check")) != nullptr) return prefixedNumber(v, "", 1, 720, 1, 3);
  if ((v = afterKey(kv, "lte.ota.auto.hours")) != nullptr) return allDigits(v, 1, 3);
  if ((v = afterKey(kv, "lte.ota.minv")) != nullptr) return allDigits(v, 4, 4);
  // Update channel: only the two built-in rolling channels. The channel picks
  // one of two fixed manifest URLs; it never takes a URL, and every image it
  // finds is still signature-checked.
  if ((v = afterKey(kv, "lte.ota.channel")) != nullptr) return eq(v, "beta") || eq(v, "stable");
  if ((v = afterKey(kv, "lte.gps")) != nullptr) return eq(v, "on") || eq(v, "off");
  if ((v = afterKey(kv, "lte.gps.interval")) != nullptr) return prefixedNumber(v, "", 0, 168, 1, 3);
  if ((v = afterKey(kv, "lte.gps.mesh")) != nullptr) return eq(v, "off") || eq(v, "coarse");
  if ((v = afterKey(kv, "lte.gps.move")) != nullptr) return allDigits(v, 1, 5);
  if ((v = afterKey(kv, "lte.gps.grid")) != nullptr) return allDigits(v, 1, 5);
  if ((v = afterKey(kv, "lte.interval")) != nullptr) return prefixedNumber(v, "", 60, 604800, 2, 6);
  if ((v = afterKey(kv, "lte.minv")) != nullptr) return allDigits(v, 4, 4);
  if ((v = afterKey(kv, "lte.clock.auto")) != nullptr) return eq(v, "on") || eq(v, "off");
  if ((v = afterKey(kv, "lte.timeout")) != nullptr) return prefixedNumber(v, "", 1, 180, 1, 3);
  if ((v = afterKey(kv, "lte.idle")) != nullptr) return prefixedNumber(v, "", 10, 600, 2, 3);
  return false;
}

bool remoteCliAllowed(const char* rest) {
  // 116 = LteCmdLine text (119) minus "cli ".
  if (!cleanLine(rest, 115)) return false;
  if (inList(rest, kCliExact)) return true;
  if (prefixedNumber(rest, "lte last ", 1, 20, 1, 2)) return true;
  if (prefixedNumber(rest, "lte help ", 1, 3, 1, 1)) return true;
  if (prefixedNumber(rest, "time ", 1000000000UL, 4294967295UL, 10, 10)) return true;
  if (strncmp(rest, "sensor get ", 11) == 0) return word(rest + 11, 24);
  if (strncmp(rest, "get ", 4) == 0) return inList(rest + 4, kGetKeys);
  if (strncmp(rest, "set ", 4) == 0) return setAllowed(rest + 4);
  if (strncmp(rest, "lte at! ", 8) == 0) {
    const char* p = rest + 8;
    const char* sp = strchr(p, ' ');
    if (!sp || sp == p || sp - p > 2) return false;
    char num[4];
    memcpy(num, p, (size_t)(sp - p));
    num[sp - p] = 0;
    if (!prefixedNumber(num, "", 1, REMOTE_AT_MAX_SEC, 1, 2)) return false;
    return remoteAtAllowed(sp + 1);
  }
  if (strncmp(rest, "lte at ", 7) == 0) return remoteAtAllowed(rest + 7);
  // Everything else is refused, including: reboot (use the top-level reboot
  // command), poweroff, shutdown, erase, start ota, clkreboot, password,
  // setperm, get acl, log, gps setloc, neighbor.remove, tempradio, region,
  // powersaving on/off, clock sync, lte off, lte abort, lte modem reset,
  // lte unenroll, lte simdet, lte test, lte gps, lte timeout/idle (use set),
  // lte update local, lte update start force, lte ufs put/rm.
  return false;
}

static void upperCopy(char* dst, size_t cap, const char* src) {
  size_t i = 0;
  for (; src[i] && i + 1 < cap; i++) {
    char c = src[i];
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    dst[i] = c;
  }
  dst[i] = 0;
}

static bool hasSub(const char* s, const char* lit) { return strstr(s, lit) != nullptr; }

// Execute or set forms that are safe: reads that need no '?', network
// diagnostics, and one-argument QCFG reads.
static const char* const kAtExec[] = {
    "AT", "ATI", "ATI0", "AT+CSQ", "AT+QCSQ", "AT+CGMR", "AT+CGMI", "AT+CGMM", "AT+GMR", "AT+GMI", "AT+GMM",
    "AT+GSN", "AT+CGSN", "AT+CIMI", "AT+QNWINFO", "AT+QSPN", "AT+CEER", "AT+QLTS", "AT+CNUM", "AT+CGPADDR",
    "AT+QGMR", "AT+QAPPVER", "AT+QIGETERROR", "AT+CLCC", nullptr};

bool remoteAtAllowed(const char* at) {
  if (!cleanLine(at, 100)) return false;
  char u[104];
  upperCopy(u, sizeof(u), at);
  if (strncmp(u, "AT", 2) != 0) return false;
  // One command only, no chained or concatenated commands.
  if (strchr(u, ';') || strchr(u, '|') || strchr(u, '\\')) return false;
  // Never: position, ICCID.
  if (hasSub(u, "GPS") || hasSub(u, "GNSS")) return false;
  if (hasSub(u, "CCID") || hasSub(u, "ICCID")) return false;
  // Never, even as a query: power down, file system, modem firmware, NV restore.
  if (hasSub(u, "QPOWD") || hasSub(u, "+QF") || hasSub(u, "FOTA") || hasSub(u, "QPRTPARA") ||
      hasSub(u, "QNVF") || hasSub(u, "QSCLK"))
    return false;
  if (inList(u, kAtExec)) return true;
  size_t n = strlen(u);
  bool test = n > 4 && u[n - 1] == '?' && u[n - 2] == '=';
  bool readq = n > 3 && u[n - 1] == '?' && !strchr(u, '=');
  if (strncmp(u, "AT+", 3) == 0 && (test || readq)) return true;
  // Network diagnostics with arguments.
  if (strncmp(u, "AT+QPING=", 9) == 0) return true;
  if (strncmp(u, "AT+QIDNSGIP=", 12) == 0) return true;
  if (eq(u, "AT+QENG=\"SERVINGCELL\"") || eq(u, "AT+QENG=\"NEIGHBOURCELL\"")) return true;
  if (strncmp(u, "AT+QLTS=", 8) == 0 && allDigits(u + 8, 1, 1)) return true;
  if (strncmp(u, "AT+CGPADDR=", 11) == 0 && allDigits(u + 11, 1, 2)) return true;
  // AT+QCFG="name" with no value reads that setting; any value is a write.
  if (strncmp(u, "AT+QCFG=\"", 9) == 0) {
    const char* q = strchr(u + 9, '"');
    return q && q[1] == 0 && q > u + 9;
  }
  // Everything else: CFUN set, ATZ, AT&F, AT&W, ATE/ATV/ATQ, IPR/IFC, CPIN=,
  // CLCK, CPWD, COPS=, CGATT=, CGACT=, CGDCONT=, QICSGP=, QIACT=, QIDEACT,
  // QIOPEN/QICLOSE/QISEND, QSSLCFG=, QCFG writes, CPSMS/QPSMS/CEDRXS/QPSMCFG,
  // QURCCFG, CMEE=, and anything not listed.
  return false;
}

void remoteRedact(char* s, size_t cap) {
  if (!s || cap == 0) return;
  char out[512];
  size_t w = 0;
  size_t i = 0;
  size_t n = strnlen(s, cap);
  while (i < n && w + 8 < sizeof(out)) {
    if (s[i] >= '0' && s[i] <= '9' && (i == 0 || !(s[i - 1] >= '0' && s[i - 1] <= '9'))) {
      size_t j = i;
      while (j < n && s[j] >= '0' && s[j] <= '9') j++;
      size_t intLen = j - i;
      size_t frac = 0;
      if (j < n && s[j] == '.') {
        size_t k = j + 1;
        while (k < n && s[k] >= '0' && s[k] <= '9') k++;
        frac = k - j - 1;
        if (frac >= 4) {
          // Swallow a sign right before the number too.
          if (w > 0 && out[w - 1] == '-') w--;
          memcpy(out + w, "[pos]", 5);
          w += 5;
          i = k;
          continue;
        }
      }
      if (intLen >= 15) {
        out[w++] = '.';
        out[w++] = '.';
        memcpy(out + w, s + j - 4, 4);
        w += 4;
        i = j;
        continue;
      }
      size_t take = intLen;
      if (w + take + 1 >= sizeof(out)) break;
      memcpy(out + w, s + i, take);
      w += take;
      i = j;
      continue;
    }
    out[w++] = s[i++];
  }
  out[w] = 0;
  size_t m = w < cap - 1 ? w : cap - 1;
  memcpy(s, out, m);
  s[m] = 0;
}

bool remoteCmdAllowed(const char* cmd) {
  if (!cmd || !cmd[0]) return false;
  // Any control byte, including newline injection, fails the exact match below.
  if (eq(cmd, "cli set lte.ota.auto on")) return true;
  if (eq(cmd, "cli set lte.ota.auto off")) return true;
  if (prefixedNumber(cmd, "checkin_interval ", 60, 604800, 2, 6)) return true;
  if (eq(cmd, "reboot")) return true;
  if (eq(cmd, "locate") || eq(cmd, "gps") || eq(cmd, "loc")) return true;
  // The portal repeater CLI: "cli " plus an allowed repeater command.
  if (strncmp(cmd, "cli ", 4) == 0) return remoteCliAllowed(cmd + 4);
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
