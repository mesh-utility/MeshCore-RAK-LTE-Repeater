#pragma once

// /lte.cfg is text: one key=value per line, LF. There is no packed binary
// record, so ignoring the old text-message keys does not shift a layout.
//
// Legacy keys sms_allow, sms_pass, sms_key, sms_ctr, and cmdpoll are
// ignored on load and are not written back. mode=sms loads as periodic.
// A save writes mode as off or periodic only.
//
// push= and push_port= are the UDP cloud-message listener. Omitted when
// they are the default (on, port 4010) so an old file round-trips without
// new lines. A missing interval= is 86400 (24 h heartbeat), not a stored 0.
// A saved interval= wins. The modem stays registered either way.
//
// url= is parsed and discarded. The check-in origin is compile-time
// LTE_DEFAULT_URL. Format and saveCfg do not write url=, so a stale
// value is cleaned on the next save.
//
// loadCfg() in LteCheckin.cpp calls lteCfgLegacySmsKey,
// lteCfgLegacyCmdPollKey, and lteCfgModeFromText, then applies GPS, TLS,
// and OTA keys and reads LittleFS. That function is not host-compiled
// (Arduino / LittleFS).
// This header is the shared policy. lteCfgScan walks a blob with the same
// mode and legacy-key rules, plus a few neighbor fields, so a host test
// can show an old file still parses.

#include "LocPolicy.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum class LteCfgMode : uint8_t { Off = 0, Periodic = 1 };

// New install and a cfg with no interval= line. A saved interval= wins.
#define LTE_CFG_DEFAULT_INTERVAL 86400u
#define LTE_CFG_DEFAULT_PUSH_PORT 4010

inline bool lteCfgLegacySmsKey(const char* key) {
  if (!key) return false;
  return strcmp(key, "sms_allow") == 0 || strcmp(key, "sms_pass") == 0 ||
         strcmp(key, "sms_key") == 0 || strcmp(key, "sms_ctr") == 0;
}

// "off" is Off. "sms", "periodic", empty, and anything else are Periodic.
// A trailing CR is not stripped. loadCfg splits on '\n' the same way, so
// "off\r" does not match "off" and loads as periodic.
inline LteCfgMode lteCfgModeFromText(const char* v) {
  if (v && strcmp(v, "off") == 0) return LteCfgMode::Off;
  return LteCfgMode::Periodic;
}

inline const char* lteCfgModeName(LteCfgMode m) {
  return (m == LteCfgMode::Off) ? "off" : "periodic";
}

// Drop one trailing CR so a CRLF line still matches the new keys.
// mode is intentionally not stripped: "off\r" stays periodic.
inline void lteCfgStripCr(char* s) {
  if (!s) return;
  size_t n = strlen(s);
  if (n && s[n - 1] == '\r') s[n - 1] = 0;
}

// Whole decimal only. "60abc" and "60\r" (if not pre-stripped) are false.
inline bool lteCfgParseU32(const char* s, uint32_t* out) {
  if (!s || !s[0] || !out) return false;
  char* end = nullptr;
  unsigned long v = strtoul(s, &end, 10);
  if (end == s || !end || *end) return false;
  *out = (uint32_t)v;
  return true;
}

// Retired fast-poll interval. Ignored on load like sms_* and not written back.
inline bool lteCfgLegacyCmdPollKey(const char* key) {
  return key && strcmp(key, "cmdpoll") == 0;
}

struct LteCfgScan {
  LteCfgMode mode;
  bool saw_mode;
  char url[120];
  char id[40];
  char token[88];
  uint32_t interval;
  bool saw_interval;
  uint16_t minv;
  bool saw_minv;
  char enroll[68];
  char loc[12];
  bool saw_loc;
  char simdet[8];
  bool saw_simdet;
  int push_on;
  int saw_push;
  int udp_on;
  int saw_udp;
  uint16_t push_port;
  int saw_push_port;
  int legacy_sms;
  int other;
};

inline void lteCfgCopyN(char* dst, size_t cap, const char* src, size_t n) {
  if (!dst || cap == 0) return;
  if (!src) n = 0;
  if (n >= cap) n = cap - 1;
  if (n) memcpy(dst, src, n);
  dst[n] = 0;
}

// Walk key=value text. Legacy text-message keys increment legacy_sms and
// do not change other fields. Unknown keys increment other and are ignored.
// Returns false only when text or out is null.
inline bool lteCfgScan(const char* text, LteCfgScan* out) {
  if (!text || !out) return false;
  memset(out, 0, sizeof(*out));
  out->mode = LteCfgMode::Periodic;
  out->interval = LTE_CFG_DEFAULT_INTERVAL;
  out->push_on = 1;
  out->udp_on = 1;
  out->push_port = LTE_CFG_DEFAULT_PUSH_PORT;
  lteCfgCopyN(out->loc, sizeof(out->loc), "hidden", 6);
  lteCfgCopyN(out->simdet, sizeof(out->simdet), "auto", 4);
  const char* p = text;
  while (*p) {
    const char* eol = p;
    while (*eol && *eol != '\n') eol++;
    size_t len = (size_t)(eol - p);
    const char* eq = nullptr;
    for (size_t i = 0; i < len; i++) {
      if (p[i] == '=') {
        eq = p + i;
        break;
      }
    }
    if (eq) {
      char key[32];
      size_t kn = (size_t)(eq - p);
      lteCfgCopyN(key, sizeof(key), p, kn);
      const char* val = eq + 1;
      size_t vn = len - kn - 1;
      if (lteCfgLegacySmsKey(key)) {
        out->legacy_sms++;
      } else if (lteCfgLegacyCmdPollKey(key)) {
        // retired fast command poll. Ignore. Dropped on the next save.
      } else if (strcmp(key, "mode") == 0) {
        char tmp[16];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        out->mode = lteCfgModeFromText(tmp);
        out->saw_mode = true;
      } else if (strcmp(key, "url") == 0) {
        // Parsed and ignored. Firmware always uses LTE_DEFAULT_URL.
        (void)val;
        (void)vn;
      } else if (strcmp(key, "id") == 0) {
        lteCfgCopyN(out->id, sizeof(out->id), val, vn);
      } else if (strcmp(key, "token") == 0) {
        lteCfgCopyN(out->token, sizeof(out->token), val, vn);
      } else if (strcmp(key, "interval") == 0) {
        char tmp[24];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        out->interval = (uint32_t)strtoul(tmp, nullptr, 10);
        out->saw_interval = true;
      } else if (strcmp(key, "minv") == 0) {
        char tmp[16];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        out->minv = (uint16_t)strtoul(tmp, nullptr, 10);
        out->saw_minv = true;
      } else if (strcmp(key, "enroll") == 0) {
        lteCfgCopyN(out->enroll, sizeof(out->enroll), val, vn);
        lteCfgStripCr(out->enroll);
      } else if (strcmp(key, "loc") == 0) {
        char tmp[16];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        lteCfgStripCr(tmp);
        LteLocPolicy pol = LteLocPolicy::Precise;
        lteLocParse(tmp, &pol);
        lteCfgCopyN(out->loc, sizeof(out->loc), lteLocName(pol), strlen(lteLocName(pol)));
        out->saw_loc = true;
      } else if (strcmp(key, "push") == 0) {
        char tmp[8];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        lteCfgStripCr(tmp);
        if (strcmp(tmp, "off") == 0) out->push_on = 0;
        else if (strcmp(tmp, "on") == 0) out->push_on = 1;
        out->saw_push = 1;
      } else if (strcmp(key, "udp") == 0) {
        char tmp[16];
        strncpy(tmp, val, sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = 0;
        lteCfgStripCr(tmp);
        if (strcmp(tmp, "off") == 0) out->udp_on = 0;
        else if (strcmp(tmp, "on") == 0) out->udp_on = 1;
        out->saw_udp = 1;
      } else if (strcmp(key, "push_port") == 0) {
        char tmp[8];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        lteCfgStripCr(tmp);
        uint32_t p = 0;
        if (lteCfgParseU32(tmp, &p) && p >= 1024u && p <= 65535u) {
          out->push_port = (uint16_t)p;
          out->saw_push_port = 1;
        }
      } else if (strcmp(key, "simdet") == 0) {
        char tmp[8];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        lteCfgStripCr(tmp);
        if (strcmp(tmp, "on") == 0 || strcmp(tmp, "off") == 0 || strcmp(tmp, "auto") == 0)
          lteCfgCopyN(out->simdet, sizeof(out->simdet), tmp, strlen(tmp));
        else
          lteCfgCopyN(out->simdet, sizeof(out->simdet), "auto", 4);
        out->saw_simdet = true;
      } else {
        out->other++;
      }
    }
    p = (*eol == '\n') ? eol + 1 : eol;
  }
  return true;
}

// Scanner fields only. enroll is omitted when empty. loc is always written
// (canonical name). Legacy sms_* and cmdpoll keys are not written.
// Returns the length, or -1 if it does not fit.
inline int lteCfgFormat(const LteCfgScan* in, char* dst, size_t cap) {
  if (!in || !dst || cap == 0) return -1;
  dst[0] = 0;
  int n = 0;
  int m = snprintf(dst, cap, "mode=%s\n", lteCfgModeName(in->mode));
  if (m < 0 || (size_t)m >= cap) return -1;
  n = m;
  if (in->id[0]) {
    m = snprintf(dst + n, cap - (size_t)n, "id=%s\n", in->id);
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
  if (in->token[0]) {
    m = snprintf(dst + n, cap - (size_t)n, "token=%s\n", in->token);
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
  if (in->saw_interval) {
    m = snprintf(dst + n, cap - (size_t)n, "interval=%lu\n", (unsigned long)in->interval);
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
  if (in->saw_minv) {
    m = snprintf(dst + n, cap - (size_t)n, "minv=%u\n", (unsigned)in->minv);
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
  if (in->enroll[0]) {
    m = snprintf(dst + n, cap - (size_t)n, "enroll=%s\n", in->enroll);
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
  m = snprintf(dst + n, cap - (size_t)n, "loc=%s\n", in->loc[0] ? in->loc : "hidden");
  if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
  n += m;
  if (in->saw_simdet && in->simdet[0]) {
    m = snprintf(dst + n, cap - (size_t)n, "simdet=%s\n", in->simdet);
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
  // Default listener (on, 4010) is omitted. push=off and a non-default port
  // are written only after the scanner saw the key.
  if (in->saw_udp && !in->udp_on) {
    m = snprintf(dst + n, cap - (size_t)n, "udp=off\n");
    if (m < 0 || (size_t)(n + m) >= cap) return -1;
    n += m;
  }
  if (in->saw_push && !in->push_on) {
    m = snprintf(dst + n, cap - (size_t)n, "push=off\n");
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
  if (in->saw_push_port && in->push_port != LTE_CFG_DEFAULT_PUSH_PORT) {
    m = snprintf(dst + n, cap - (size_t)n, "push_port=%u\n", (unsigned)in->push_port);
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
  return n;
}

// Placeholders written when credentials are cleared. tokenReady()/configured()
// are false for these (token contains REPLACE, id is device-id).
#define LTE_CFG_DEFAULT_ID "device-id"
#define LTE_CFG_DEFAULT_TOKEN "REPLACE_WITH_DEVICE_KEY"

// Drop every enroll= line. Replace id= and token= with the compiled defaults
// (or append them when the file had neither). Every other line is copied,
// including unknown keys. Returns the length, or -1 if it does not fit.
// Firmware unenroll assigns the same three fields and saveCfg rewrites
// /lte.cfg from RAM, so apn, gps, ota, interval, loc, and the rest stay.
// url= is dropped here so a stale check-in origin is not kept.
inline int lteCfgUnenrollText(const char* in, char* dst, size_t cap) {
  if (!in || !dst || cap == 0) return -1;
  size_t n = 0;
  bool sawId = false;
  bool sawTok = false;
  const char* p = in;
  while (*p) {
    const char* eol = p;
    while (*eol && *eol != '\n') eol++;
    size_t len = (size_t)(eol - p);
    const char* eq = nullptr;
    for (size_t i = 0; i < len; i++) {
      if (p[i] == '=') {
        eq = p + i;
        break;
      }
    }
    int kind = 0;  // 0 keep, 1 drop, 2 id, 3 token
    if (eq) {
      char key[32];
      lteCfgCopyN(key, sizeof(key), p, (size_t)(eq - p));
      if (strcmp(key, "enroll") == 0 || strcmp(key, "url") == 0) kind = 1;
      else if (strcmp(key, "id") == 0) kind = 2;
      else if (strcmp(key, "token") == 0) kind = 3;
    }
    const char* put = nullptr;
    if (kind == 2 && !sawId) {
      put = "id=" LTE_CFG_DEFAULT_ID "\n";
      sawId = true;
    } else if (kind == 3 && !sawTok) {
      put = "token=" LTE_CFG_DEFAULT_TOKEN "\n";
      sawTok = true;
    } else if (kind == 0) {
      if (n + len + 1 >= cap) return -1;
      if (len) memcpy(dst + n, p, len);
      n += len;
      dst[n++] = '\n';
    }
    if (put) {
      size_t L = strlen(put);
      if (n + L >= cap) return -1;
      memcpy(dst + n, put, L);
      n += L;
    }
    p = (*eol == '\n') ? eol + 1 : eol;
  }
  if (!sawId) {
    const char* put = "id=" LTE_CFG_DEFAULT_ID "\n";
    size_t L = strlen(put);
    if (n + L >= cap) return -1;
    memcpy(dst + n, put, L);
    n += L;
  }
  if (!sawTok) {
    const char* put = "token=" LTE_CFG_DEFAULT_TOKEN "\n";
    size_t L = strlen(put);
    if (n + L >= cap) return -1;
    memcpy(dst + n, put, L);
    n += L;
  }
  if (n >= cap) return -1;
  dst[n] = 0;
  return (int)n;
}
