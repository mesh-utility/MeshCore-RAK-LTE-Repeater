#pragma once

// Next beta after Stable 1. Pure C++11, no Arduino. Host-tested (tools/rak-lte/test_ota_flashway.cpp).
//
// How the last LTE OTA image was obtained, kept in LittleFS (/lte.otaway) from just before the
// RAM flasher runs until the next boot reads it. The flasher's own result ("ok <size>B") lives in
// persistent RAM and is unchanged; this record only adds a suffix to it in "lte update status":
//   flash ok 688204B delta 9139B                 rebuilt from an RKD1 delta patch of 9139 bytes
//   flash ok 688204B full                        full image, no delta was offered (or lte update local)
//   flash ok 688204B full (fb: base mismatch)    a delta was offered or tried, then the full image was used
// File text: "D <patch bytes>\n", "F\n" or "B <reason>\n".

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const size_t kOtaWayReasonMax = 18;

enum OtaWayKind : uint8_t { OTA_WAY_NONE = 0, OTA_WAY_DELTA = 1, OTA_WAY_FULL = 2, OTA_WAY_FALLBACK = 3 };

struct OtaWay {
  uint8_t kind;
  uint32_t patch;
  char reason[kOtaWayReasonMax + 1];
};

// Keeps reason text short and plain: printable ASCII, no '|', at most kOtaWayReasonMax chars.
static inline void otaWayCleanReason(const char* in, char* out, size_t cap) {
  if (!out || cap == 0) return;
  size_t n = 0;
  if (in) {
    for (; *in && n + 1 < cap && n < kOtaWayReasonMax; in++) {
      unsigned char c = (unsigned char)*in;
      out[n++] = (c < 0x20 || c > 0x7e || c == '|') ? ' ' : (char)c;
    }
  }
  while (n > 0 && out[n - 1] == ' ') n--;
  out[n] = 0;
  if (n == 0) {
    const char* d = "delta";
    for (size_t i = 0; d[i] && i + 1 < cap; i++) out[i] = d[i], out[i + 1] = 0;
  }
}

// Serializes a record. Returns length written (0 when kind is none or the buffer is too small).
static inline size_t otaWayFormat(const OtaWay* w, char* out, size_t cap) {
  if (!out || cap == 0) return 0;
  out[0] = 0;
  if (!w) return 0;
  int n = -1;
  if (w->kind == OTA_WAY_DELTA) n = snprintf(out, cap, "D %lu\n", (unsigned long)w->patch);
  else if (w->kind == OTA_WAY_FULL) n = snprintf(out, cap, "F\n");
  else if (w->kind == OTA_WAY_FALLBACK) {
    char r[kOtaWayReasonMax + 1];
    otaWayCleanReason(w->reason, r, sizeof(r));
    n = snprintf(out, cap, "B %s\n", r);
  }
  if (n <= 0 || (size_t)n >= cap) {
    out[0] = 0;
    return 0;
  }
  return (size_t)n;
}

// Parses file text. Returns false (kind none) for empty or unknown content.
static inline bool otaWayParse(const char* text, OtaWay* w) {
  if (!w) return false;
  w->kind = OTA_WAY_NONE;
  w->patch = 0;
  w->reason[0] = 0;
  if (!text) return false;
  if (text[0] == 'F' && (text[1] == 0 || text[1] == '\n' || text[1] == '\r')) {
    w->kind = OTA_WAY_FULL;
    return true;
  }
  if (text[0] == 'D' && text[1] == ' ') {
    uint32_t v = 0;
    const char* p = text + 2;
    if (*p < '0' || *p > '9') return false;
    for (int digits = 0; *p >= '0' && *p <= '9'; p++, digits++) {
      if (digits >= 9) return false;
      v = v * 10u + (uint32_t)(*p - '0');
    }
    if (*p != 0 && *p != '\n' && *p != '\r') return false;
    w->kind = OTA_WAY_DELTA;
    w->patch = v;
    return true;
  }
  if (text[0] == 'B' && text[1] == ' ') {
    char r[kOtaWayReasonMax + 2];
    size_t n = 0;
    for (const char* p = text + 2; *p && *p != '\n' && *p != '\r' && n + 1 < sizeof(r); p++) r[n++] = *p;
    r[n] = 0;
    otaWayCleanReason(r, w->reason, sizeof(w->reason));
    w->kind = OTA_WAY_FALLBACK;
    return true;
  }
  return false;
}

// Appends the suffix to the flasher result text, only when that text is a success ("ok ...").
// Longest suffix: " full (fb: " + 18 + ")" = 30 chars.
static inline void otaWayAppend(char* flashText, size_t cap, const OtaWay* w) {
  if (!flashText || !w || cap == 0 || w->kind == OTA_WAY_NONE) return;
  if (strncmp(flashText, "ok ", 3) != 0) return;
  size_t n = strlen(flashText);
  if (n >= cap) return;
  int m = -1;
  if (w->kind == OTA_WAY_DELTA) m = snprintf(flashText + n, cap - n, " delta %luB", (unsigned long)w->patch);
  else if (w->kind == OTA_WAY_FULL) m = snprintf(flashText + n, cap - n, " full");
  else if (w->kind == OTA_WAY_FALLBACK) {
    char r[kOtaWayReasonMax + 1];
    otaWayCleanReason(w->reason, r, sizeof(r));
    m = snprintf(flashText + n, cap - n, " full (fb: %s)", r);
  }
  if (m < 0 || (size_t)m >= cap - n) flashText[n] = 0;  // does not fit: keep the plain result
}
