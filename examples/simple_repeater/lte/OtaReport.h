#pragma once

// Beta.3 rolling fix. Pure C++11. No Arduino. Host-tested (tools/rak-lte/test_ota_report.cpp).
//
// The repeater's last update phase and result ("err | update: err pdp rebuild") used to reach the
// portal only when someone ran "lte update status". The status check-in now carries the same text as
// an extra "ota" field, so the portal can end a failed update on its own. RAM only: after a reboot
// (including the one after a good flash) the phase is idle and the result is none, and the field is left out.
// The text is the same "<phase> | <result>" the status command starts with. Quotes, backslashes and
// control or non-ASCII bytes become spaces so the JSON stays valid.

#include <stddef.h>
#include <string.h>

// Writes "<phase> | <result>" to out. Returns its length, or 0 (out = "") when there is nothing to report.
static inline size_t otaReportText(const char* phase, const char* result, char* out, size_t cap) {
  if (!out || cap == 0) return 0;
  out[0] = 0;
  if (!phase) phase = "";
  if (!result) result = "";
  bool idle = phase[0] == 0 || strcmp(phase, "idle") == 0;
  bool none = result[0] == 0 || strcmp(result, "none") == 0;
  if (idle && none) return 0;
  size_t n = 0;
  const char* parts[3] = {phase[0] ? phase : "idle", " | ", none ? "none" : result};
  for (int p = 0; p < 3; p++) {
    for (const char* s = parts[p]; *s; s++) {
      if (n + 1 >= cap) {
        out[n] = 0;
        return n;
      }
      unsigned char c = (unsigned char)*s;
      out[n++] = (c < 0x20 || c > 0x7e || c == '"' || c == '\\') ? ' ' : (char)c;
    }
  }
  out[n] = 0;
  return n;
}
