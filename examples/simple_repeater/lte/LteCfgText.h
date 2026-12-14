#pragma once

// /lte.cfg is text: one key=value per line, LF. There is no packed binary
// record, so ignoring the old text-message keys does not shift a layout.
//
// Legacy keys sms_allow, sms_pass, sms_key, and sms_ctr are ignored on
// load and are not written back. mode=sms loads as periodic. A save writes
// mode as off or periodic only.
//
// loadCfg() in LteCheckin.cpp calls lteCfgLegacySmsKey and
// lteCfgModeFromText, then applies GPS, TLS, and OTA keys and reads
// LittleFS. That function is not host-compiled (Arduino / LittleFS).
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

// Missing key -> 60. 0 stays off. 15..3600 stays. Anything else -> 60.
inline uint32_t lteCfgCmdPollClamp(uint32_t v, bool saw) {
  if (!saw) return 60;
  if (v == 0) return 0;
  if (v >= 15u && v <= 3600u) return v;
  return 60;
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
  uint32_t cmdpoll;
  bool saw_cmdpoll;
  char loc[12];
  bool saw_loc;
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
  out->cmdpoll = 60;
  lteCfgCopyN(out->loc, sizeof(out->loc), "hidden", 6);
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
      } else if (strcmp(key, "mode") == 0) {
        char tmp[16];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        out->mode = lteCfgModeFromText(tmp);
        out->saw_mode = true;
      } else if (strcmp(key, "url") == 0) {
        lteCfgCopyN(out->url, sizeof(out->url), val, vn);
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
      } else if (strcmp(key, "cmdpoll") == 0) {
        char tmp[24];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        lteCfgStripCr(tmp);
        uint32_t raw = 0;
        out->saw_cmdpoll = true;
        if (!lteCfgParseU32(tmp, &raw)) out->cmdpoll = 60;
        else out->cmdpoll = lteCfgCmdPollClamp(raw, true);
      } else if (strcmp(key, "loc") == 0) {
        char tmp[16];
        lteCfgCopyN(tmp, sizeof(tmp), val, vn);
        lteCfgStripCr(tmp);
        LteLocPolicy pol = LteLocPolicy::Hidden;
        lteLocParse(tmp, &pol);
        lteCfgCopyN(out->loc, sizeof(out->loc), lteLocName(pol), strlen(lteLocName(pol)));
        out->saw_loc = true;
      } else {
        out->other++;
      }
    }
    p = (*eol == '\n') ? eol + 1 : eol;
  }
  return true;
}

// Scanner fields only. enroll is omitted when empty. cmdpoll and loc are always
// written (loc is the canonical name). Legacy sms_* keys are not written.
// Returns the length, or -1 if it does not fit.
inline int lteCfgFormat(const LteCfgScan* in, char* dst, size_t cap) {
  if (!in || !dst || cap == 0) return -1;
  dst[0] = 0;
  int n = 0;
  int m = snprintf(dst, cap, "mode=%s\n", lteCfgModeName(in->mode));
  if (m < 0 || (size_t)m >= cap) return -1;
  n = m;
  if (in->url[0]) {
    m = snprintf(dst + n, cap - (size_t)n, "url=%s\n", in->url);
    if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
    n += m;
  }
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
  m = snprintf(dst + n, cap - (size_t)n, "cmdpoll=%lu\nloc=%s\n", (unsigned long)in->cmdpoll,
               in->loc[0] ? in->loc : "hidden");
  if (m < 0 || (size_t)n + (size_t)m >= cap) return -1;
  n += m;
  return n;
}
