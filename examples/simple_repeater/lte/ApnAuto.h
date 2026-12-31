#pragma once
#include <string.h>
#include <stddef.h>
#include <stdint.h>

// APN auto-detect (1.0.1-beta.3).
//
// lte.apn "auto" (the default for fresh installs) or unset/blank means: pick the APN from the
// SIM's ICCID issuer prefix. A saved value equal to the old default "hologram" is also treated
// as auto; a Hologram SIM still gets "hologram" from the table. Any other saved value is a manual
// APN and always wins.
//
// Prefix table (ICCID = 89 + issuer; BG77 AT+QCCID returns 20 digits incl. the Luhn digit):
//   898822  1NCE (issuer 228)          -> sensor.net
//   898828  1NCE (issuer 280)          -> sensor.net
//   8944    Hologram Global-1 (G1)     -> hologram
//   8935    Hologram Global-2 (G2)     -> hologram
//   894642  Hologram Global-3 (G3)     -> hologram   (the old bench Hologram SIM ..6847 is 894642..)
//   anything else                      -> "" (attach with an empty APN; the network assigns one, read via CGCONTRDP)
// Keep this table small; add a row only for a SIM family that is actually sold or used.

enum LteApnSrc : uint8_t { LTE_APN_MANUAL = 0, LTE_APN_ICCID = 1, LTE_APN_NETWORK = 2 };

struct LteApnPrefix { const char* prefix; const char* apn; };

static const LteApnPrefix kLteApnPrefixes[] = {
  {"898822", "sensor.net"},
  {"898828", "sensor.net"},
  {"894642", "hologram"},
  {"8944", "hologram"},
  {"8935", "hologram"},
};

inline bool lteApnIsAuto(const char* saved) {
  if (!saved || !saved[0]) return true;
  if (strcmp(saved, "hologram") == 0) return true;  // old default
  const char* a = "auto";
  for (size_t i = 0;; i++) {
    char c = saved[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c != a[i]) return false;
    if (!c) return true;
  }
}

// APN for an ICCID by issuer prefix, or "" when unknown / no ICCID.
inline const char* lteApnForIccid(const char* iccid) {
  if (!iccid || strlen(iccid) < 6) return "";
  for (size_t i = 0; i < sizeof(kLteApnPrefixes) / sizeof(kLteApnPrefixes[0]); i++) {
    size_t n = strlen(kLteApnPrefixes[i].prefix);
    if (strncmp(iccid, kLteApnPrefixes[i].prefix, n) == 0) return kLteApnPrefixes[i].apn;
  }
  return "";
}

// Resolve the APN to configure. out gets the APN ("" = network-assigned). Returns the source.
inline LteApnSrc lteApnResolve(const char* saved, const char* iccid, char* out, size_t cap) {
  if (!out || cap == 0) return LTE_APN_MANUAL;
  out[0] = 0;
  if (!lteApnIsAuto(saved)) {
    snprintf(out, cap, "%s", saved);
    return LTE_APN_MANUAL;
  }
  const char* a = lteApnForIccid(iccid);
  snprintf(out, cap, "%s", a);
  return a[0] ? LTE_APN_ICCID : LTE_APN_NETWORK;
}

inline const char* lteApnSrcName(LteApnSrc s) {
  return s == LTE_APN_MANUAL ? "manual" : (s == LTE_APN_ICCID ? "iccid" : "network");
}

// +CGCONTRDP: <cid>,<bearer>,"<apn>",...  Copies the network APN (field 2) into out.
// Only used for display when the source is "network". Does not touch DNS handling.
inline bool lteParseContRdpApn(const char* resp, char* out, size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = 0;
  if (!resp) return false;
  const char* p = strstr(resp, "+CGCONTRDP:");
  if (!p) return false;
  p += 11;
  int commas = 0;
  while (*p && *p != '\r' && *p != '\n' && commas < 2) {
    if (*p == ',') commas++;
    p++;
  }
  if (commas < 2) return false;
  while (*p == ' ') p++;
  if (*p == '"') p++;
  size_t n = 0;
  while (*p && *p != '"' && *p != ',' && *p != '\r' && *p != '\n' && n + 1 < cap) out[n++] = *p++;
  out[n] = 0;
  return n > 0;
}
