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

#include <stddef.h>
#include <stdint.h>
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
      } else {
        out->other++;
      }
    }
    p = (*eol == '\n') ? eol + 1 : eol;
  }
  return true;
}
