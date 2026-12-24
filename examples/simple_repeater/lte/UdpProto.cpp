#include "UdpProto.h"

#include <bearssl_aead.h>
#include <bearssl_block.h>
#include <bearssl_hash.h>
#include <bearssl_hmac.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static inline void putBe16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)(v & 0xFF);
}

static inline void putBe24(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)((v >> 16) & 0xFF);
  p[1] = (uint8_t)((v >> 8) & 0xFF);
  p[2] = (uint8_t)(v & 0xFF);
}

static inline void putBe32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)(v & 0xFF);
}

static inline uint32_t getBe32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void udpDeriveKey(const char* token, size_t tokenLen, uint8_t outKey[16]) {
  static const char kMsg[] = "meshcore-udp-bridge-v1";
  br_hmac_key_context kc;
  br_hmac_context hc;
  uint8_t mac[32];
  br_hmac_key_init(&kc, &br_sha256_vtable, token, tokenLen);
  br_hmac_init(&hc, &kc, 0);
  br_hmac_update(&hc, kMsg, sizeof(kMsg) - 1);
  br_hmac_out(&hc, mac);
  memcpy(outKey, mac, 16);
}

static bool b32val(char c, uint64_t* out) {
  if (c >= 'a' && c <= 'z') {
    *out = (uint64_t)(c - 'a');
    return true;
  }
  if (c >= '2' && c <= '7') {
    *out = (uint64_t)(c - '2') + 26ULL;
    return true;
  }
  return false;
}

static char b32chr(uint64_t v) {
  return (v < 26) ? (char)('a' + v) : (char)('2' + (v - 26));
}

bool udpPackId(const char* id, uint8_t out[7]) {
  if (!id || strlen(id) != 10) return false;
  if (id[0] < 'a' || id[0] > 'z') return false;
  uint64_t bits = (uint64_t)(id[0] - 'a');
  for (int i = 1; i < 10; i++) {
    uint64_t v = 0;
    if (!b32val(id[i], &v)) return false;
    bits = (bits << 5) | v;
  }
  bits <<= 2;
  for (int i = 6; i >= 0; i--) {
    out[i] = (uint8_t)(bits & 0xFF);
    bits >>= 8;
  }
  return true;
}

bool udpUnpackId(const uint8_t in[7], char out[11]) {
  uint64_t bits = 0;
  for (int i = 0; i < 7; i++) bits = (bits << 8) | (uint64_t)in[i];
  if ((bits & 3ULL) != 0 || (bits >> 52) != 0) return false;
  bits >>= 2;
  for (int i = 9; i >= 1; i--) {
    out[i] = b32chr(bits & 31ULL);
    bits >>= 5;
  }
  if (bits > 25) return false;
  out[0] = (char)('a' + bits);
  out[10] = 0;
  return true;
}

void udpNonce(uint8_t dir, uint16_t epoch, const uint8_t devBin[7], uint32_t ctr, uint8_t out[12]) {
  out[0] = dir;
  out[1] = (uint8_t)(epoch >> 8);
  out[2] = (uint8_t)(epoch & 0xFF);
  out[3] = (uint8_t)((ctr >> 16) & 0xFF);
  out[4] = (uint8_t)((ctr >> 8) & 0xFF);
  out[5] = (uint8_t)(ctr & 0xFF);
  memcpy(out + 6, devBin + 1, 6);
}

int udpSeal(const uint8_t key[16], uint8_t dir, uint8_t op, const char* devId,
            uint16_t epoch, uint32_t ctr, const uint8_t* pt, size_t ptLen,
            uint8_t* out, size_t outCap) {
  return udpSealVer(key, UDP_VERSION, dir, op, devId, epoch, ctr, pt, ptLen, out, outCap);
}

int udpSealVer(const uint8_t key[16], uint8_t ver, uint8_t dir, uint8_t op, const char* devId,
               uint16_t epoch, uint32_t ctr, const uint8_t* pt, size_t ptLen,
               uint8_t* out, size_t outCap) {
  if (!key || !devId || !out) return -1;
  if (ver != UDP_VERSION && ver != UDP_VERSION_2) return -1;
  if (ctr > 0xFFFFFFUL) return -1;
  size_t total = UDP_OVERHEAD + ptLen;
  if (total > UDP_MAX_DGRAM || total > outCap) return -1;

  uint8_t devBin[7];
  if (!udpPackId(devId, devBin)) return -1;

  out[0] = UDP_MAGIC;
  out[1] = (uint8_t)((ver << 4) | (op & 0x0F));
  memcpy(out + 2, devBin, 7);
  out[9]  = (uint8_t)((ctr >> 16) & 0xFF);
  out[10] = (uint8_t)((ctr >> 8) & 0xFF);
  out[11] = (uint8_t)(ctr & 0xFF);

  if (ptLen > 0 && pt) memcpy(out + UDP_HEADER_LEN, pt, ptLen);

  uint8_t nonce[12];
  udpNonce(dir, epoch, devBin, ctr, nonce);

  br_aes_ct_ctr_keys aes;
  br_gcm_context gc;
  br_aes_ct_ctr_init(&aes, key, 16);
  br_gcm_init(&gc, &aes.vtable, br_ghash_ctmul32);
  br_gcm_reset(&gc, nonce, sizeof(nonce));
  br_gcm_aad_inject(&gc, out, UDP_HEADER_LEN);
  br_gcm_flip(&gc);
  if (ptLen > 0) br_gcm_run(&gc, 1, out + UDP_HEADER_LEN, ptLen);
  br_gcm_get_tag(&gc, out + UDP_HEADER_LEN + ptLen);
  return (int)total;
}

int udpOpen(const uint8_t key[16], uint8_t dir, uint16_t epoch,
            const uint8_t* pkt, size_t pktLen, UdpHeader* hdrOut,
            uint8_t* ptOut, size_t ptCap) {
  if (!key || !pkt || !hdrOut) return -1;
  if (pktLen < UDP_OVERHEAD || pktLen > UDP_MAX_DGRAM) return -1;
  uint8_t ver = (uint8_t)(pkt[1] >> 4);
  if (pkt[0] != UDP_MAGIC || (ver != UDP_VERSION && ver != UDP_VERSION_2)) return -1;

  UdpHeader h;
  memset(&h, 0, sizeof(h));
  h.ver = ver;
  h.op = pkt[1] & 0x0F;
  memcpy(h.devBin, pkt + 2, 7);
  if (!udpUnpackId(h.devBin, h.dev)) return -1;
  h.ctr = ((uint32_t)pkt[9] << 16) | ((uint32_t)pkt[10] << 8) | (uint32_t)pkt[11];

  size_t ptLen = pktLen - UDP_OVERHEAD;
  if (ptLen > ptCap) return -1;
  if (ptLen > 0 && ptOut) memcpy(ptOut, pkt + UDP_HEADER_LEN, ptLen);

  uint8_t nonce[12];
  udpNonce(dir, epoch, h.devBin, h.ctr, nonce);

  br_aes_ct_ctr_keys aes;
  br_gcm_context gc;
  br_aes_ct_ctr_init(&aes, key, 16);
  br_gcm_init(&gc, &aes.vtable, br_ghash_ctmul32);
  br_gcm_reset(&gc, nonce, sizeof(nonce));
  br_gcm_aad_inject(&gc, pkt, UDP_HEADER_LEN);
  br_gcm_flip(&gc);
  if (ptLen > 0 && ptOut) br_gcm_run(&gc, 0, ptOut, ptLen);
  if (br_gcm_check_tag(&gc, pkt + UDP_HEADER_LEN + ptLen) != 1) return -1;

  *hdrOut = h;
  return (int)ptLen;
}

bool udpParsePong(const uint8_t* pt, size_t ptLen, uint8_t* statusOut, uint32_t* serverUnixOut) {
  if (!pt || ptLen < 5) return false;
  if (statusOut) *statusOut = pt[0];
  if (serverUnixOut) *serverUnixOut = getBe32(pt + 1);
  return true;
}

static bool parseCmdList(const uint8_t* pt, size_t ptLen, size_t pos,
                         UdpCmdItem* cmds, int maxCmds, int* cmdCountOut) {
  if (pos >= ptLen) return false;
  uint8_t n = pt[pos++];
  int outN = 0;
  for (uint8_t i = 0; i < n; i++) {
    if (pos >= ptLen) return false;
    uint8_t idLen = pt[pos++];
    if (pos + idLen > ptLen) return false;
    const uint8_t* idPtr = pt + pos;
    pos += idLen;
    if (pos >= ptLen) return false;
    uint8_t txtLen = pt[pos++];
    if (pos + txtLen > ptLen) return false;
    const uint8_t* txtPtr = pt + pos;
    pos += txtLen;
    if (cmds && outN < maxCmds) {
      size_t ci = idLen < sizeof(cmds[outN].id) - 1 ? idLen : sizeof(cmds[outN].id) - 1;
      memcpy(cmds[outN].id, idPtr, ci);
      cmds[outN].id[ci] = 0;
      size_t ct = txtLen < sizeof(cmds[outN].text) - 1 ? txtLen : sizeof(cmds[outN].text) - 1;
      memcpy(cmds[outN].text, txtPtr, ct);
      cmds[outN].text[ct] = 0;
      outN++;
    }
  }
  if (cmdCountOut) *cmdCountOut = outN;
  return true;
}

bool udpParseResp(const uint8_t* pt, size_t ptLen, uint8_t* statusOut,
                  UdpCmdItem* cmds, int maxCmds, int* cmdCountOut) {
  if (!pt || ptLen < 1) return false;
  if (statusOut) *statusOut = pt[0];
  if (cmdCountOut) *cmdCountOut = 0;
  if (ptLen == 1) return true;
  return parseCmdList(pt, ptLen, 1, cmds, maxCmds, cmdCountOut);
}

bool udpParseRespV2(const uint8_t* pt, size_t ptLen, uint8_t* statusOut,
                    uint32_t* latestOtaSeqOut, UdpCmdItem* cmds, int maxCmds, int* cmdCountOut) {
  if (!pt || ptLen < 1) return false;
  uint8_t hdr = pt[0];
  if (statusOut) *statusOut = hdr & 0x0F;
  if (latestOtaSeqOut) *latestOtaSeqOut = 0;
  if (cmdCountOut) *cmdCountOut = 0;
  size_t pos = 1;
  if (hdr & UDP_RESP_FLAG_OTA) {
    if (pos + 4 > ptLen) return false;
    if (latestOtaSeqOut) *latestOtaSeqOut = getBe32(pt + pos);
    pos += 4;
  }
  if (hdr & UDP_RESP_FLAG_CMDS) {
    return parseCmdList(pt, ptLen, pos, cmds, maxCmds, cmdCountOut);
  }
  return pos == ptLen;
}

int udpBuildCmdAck(const char* id, const char* cmd, const char* output, const char* err,
                   uint8_t* out, size_t cap, bool dryRun) {
  if (!out || cap < 8) return -1;
  size_t idLen = id ? strlen(id) : 0;
  size_t cmdLen = cmd ? strlen(cmd) : 0;
  size_t outLen = output ? strlen(output) : 0;
  size_t errLen = err ? strlen(err) : 0;
  if (idLen > 24) idLen = 24;
  if (cmdLen > 120) cmdLen = 120;
  if (errLen > 40) errLen = 40;
  size_t maxPt = cap < (UDP_MAX_DGRAM - UDP_OVERHEAD) ? cap : (UDP_MAX_DGRAM - UDP_OVERHEAD);
  size_t fixed = 1 + 1 + idLen + 1 + cmdLen + 2 + 1 + errLen;
  if (fixed > maxPt) return -1;
  if (outLen > maxPt - fixed) outLen = maxPt - fixed;

  size_t p = 0;
  out[p++] = dryRun ? UDP_FLAG_DRYRUN : 0x00;
  out[p++] = (uint8_t)idLen;
  if (idLen) { memcpy(out + p, id, idLen); p += idLen; }
  out[p++] = (uint8_t)cmdLen;
  if (cmdLen) { memcpy(out + p, cmd, cmdLen); p += cmdLen; }
  putBe16(out + p, (uint16_t)outLen);
  p += 2;
  if (outLen) { memcpy(out + p, output, outLen); p += outLen; }
  out[p++] = (uint8_t)errLen;
  if (errLen) { memcpy(out + p, err, errLen); p += errLen; }
  return (int)p;
}

void udpCiBegin(UdpCheckinEnc* e, uint8_t* dst, size_t dstCap, uint32_t uptimeS, uint8_t wake, bool dryRun) {
  udpCiBeginV2(e, dst, dstCap, uptimeS, wake, dryRun, false);
}

void udpCiBeginV2(UdpCheckinEnc* e, uint8_t* dst, size_t dstCap, uint32_t uptimeOrDelta, uint8_t wake, bool dryRun, bool isDelta) {
  e->buf = dst;
  e->cap = dstCap < (UDP_MAX_DGRAM - UDP_OVERHEAD) ? dstCap : (UDP_MAX_DGRAM - UDP_OVERHEAD);
  e->present = 0;
  e->overflow = false;
  size_t hdrLen = isDelta ? 8 : 10;
  if (!e->buf || e->cap < hdrLen) {
    e->len = 0;
    e->presentOff = 0;
    e->overflow = true;
    return;
  }
  uint8_t flags = (dryRun ? UDP_FLAG_DRYRUN : 0) | (isDelta ? UDP_FLAG_DELTA : 0);
  e->buf[0] = flags;
  if (isDelta) {
    uint16_t dt = uptimeOrDelta > 65535UL ? 65535U : (uint16_t)uptimeOrDelta;
    putBe16(e->buf + 1, dt);
    e->buf[3] = wake;
    e->presentOff = 4;
    e->len = 8;
  } else {
    putBe32(e->buf + 1, uptimeOrDelta);
    e->buf[5] = wake;
    e->presentOff = 6;
    e->len = 10;
  }
}

bool udpCiPutU8(UdpCheckinEnc* e, uint8_t bit, uint8_t v) {
  if (e->overflow || e->len + 1 > e->cap) { e->overflow = true; return false; }
  e->present |= (1UL << bit);
  e->buf[e->len++] = v;
  return true;
}

bool udpCiPutI8(UdpCheckinEnc* e, uint8_t bit, int8_t v) {
  return udpCiPutU8(e, bit, (uint8_t)v);
}

bool udpCiPutU16(UdpCheckinEnc* e, uint8_t bit, uint16_t v) {
  if (e->overflow || e->len + 2 > e->cap) { e->overflow = true; return false; }
  e->present |= (1UL << bit);
  putBe16(e->buf + e->len, v);
  e->len += 2;
  return true;
}

bool udpCiPutI16(UdpCheckinEnc* e, uint8_t bit, int16_t v) {
  return udpCiPutU16(e, bit, (uint16_t)v);
}

bool udpCiPutU32(UdpCheckinEnc* e, uint8_t bit, uint32_t v) {
  if (e->overflow || e->len + 4 > e->cap) { e->overflow = true; return false; }
  e->present |= (1UL << bit);
  putBe32(e->buf + e->len, v);
  e->len += 4;
  return true;
}

bool udpCiPutStr(UdpCheckinEnc* e, uint8_t bit, const char* s, size_t maxLen) {
  if (!s) return false;
  size_t n = strlen(s);
  if (n > maxLen) n = maxLen;
  if (n > 255) n = 255;
  if (e->overflow || e->len + 1 + n > e->cap) { e->overflow = true; return false; }
  e->present |= (1UL << bit);
  e->buf[e->len++] = (uint8_t)n;
  if (n) { memcpy(e->buf + e->len, s, n); e->len += n; }
  return true;
}

bool udpCiPutCoord(UdpCheckinEnc* e, uint8_t bit, double deg) {
  int32_t v = (int32_t)llround(deg * 1e7);
  return udpCiPutU32(e, bit, (uint32_t)v);
}

bool udpCiPutRsrpV2(UdpCheckinEnc* e, int16_t rsrp) {
  int v = (int)rsrp + 140;
  if (v < 0) v = 0;
  if (v > 255) v = 255;
  return udpCiPutU8(e, 4, (uint8_t)v);
}

static bool ciContains(const char* hay, const char* needle) {
  if (!hay || !needle || !*needle) return false;
  size_t nl = strlen(needle);
  for (const char* p = hay; *p; p++) {
    size_t i = 0;
    while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
    if (i == nl) return true;
  }
  return false;
}

uint8_t udpCarrierId(const char* op, uint32_t* mccMncOut) {
  if (mccMncOut) *mccMncOut = 0;
  if (!op || !op[0]) return UDP_CARRIER_UNKNOWN_STR;
  if (ciContains(op, "verizon") || strcmp(op, "VZW") == 0 || strcmp(op, "311480") == 0 || strcmp(op, "311-480") == 0)
    return UDP_CARRIER_VERIZON;
  if (ciContains(op, "t-mobile") || ciContains(op, "tmobile") || strcmp(op, "TMO") == 0 || strcmp(op, "310260") == 0 || strcmp(op, "310-260") == 0)
    return UDP_CARRIER_TMOBILE;
  if (ciContains(op, "at&t") || ciContains(op, "cingular") || strcmp(op, "ATT") == 0 || strcmp(op, "310410") == 0 || strcmp(op, "310-410") == 0)
    return UDP_CARRIER_ATT;
  if (ciContains(op, "us cellular") || ciContains(op, "uscellular") || strcmp(op, "311580") == 0)
    return UDP_CARRIER_USCELLULAR;
  if (ciContains(op, "dish") || strcmp(op, "313340") == 0)
    return UDP_CARRIER_DISH;
  if (ciContains(op, "rogers") || strcmp(op, "302720") == 0)
    return UDP_CARRIER_ROGERS;
  if (ciContains(op, "bell") || strcmp(op, "302610") == 0)
    return UDP_CARRIER_BELL;
  if (ciContains(op, "telus") || strcmp(op, "302220") == 0)
    return UDP_CARRIER_TELUS;

  // Check for 5- or 6-digit numeric MCC-MNC (with optional '-')
  char digits[8];
  size_t dn = 0;
  bool validNum = true;
  for (const char* p = op; *p; p++) {
    if (*p == '-' || *p == ' ') continue;
    if (*p >= '0' && *p <= '9' && dn < 6) {
      digits[dn++] = *p;
    } else {
      validNum = false;
      break;
    }
  }
  if (validNum && (dn == 5 || dn == 6)) {
    digits[dn] = 0;
    uint32_t code = (uint32_t)strtoul(digits, NULL, 10);
    if (code > 0 && code <= 0xFFFFFFUL) {
      if (mccMncOut) *mccMncOut = code;
      return UDP_CARRIER_UNKNOWN_MCCMNC;
    }
  }
  return UDP_CARRIER_UNKNOWN_STR;
}

bool udpCiPutCarrierV2(UdpCheckinEnc* e, const char* op) {
  if (!op || !op[0] || e->overflow) return false;
  uint32_t code = 0;
  uint8_t cid = udpCarrierId(op, &code);
  if (cid == UDP_CARRIER_UNKNOWN_MCCMNC) {
    if (e->len + 4 > e->cap) { e->overflow = true; return false; }
    e->present |= (1UL << 10);
    e->buf[e->len++] = cid;
    putBe24(e->buf + e->len, code);
    e->len += 3;
    return true;
  }
  if (cid == UDP_CARRIER_UNKNOWN_STR) {
    size_t n = strlen(op);
    if (n > 32) n = 32;
    if (e->len + 2 + n > e->cap) { e->overflow = true; return false; }
    e->present |= (1UL << 10);
    e->buf[e->len++] = cid;
    e->buf[e->len++] = (uint8_t)n;
    memcpy(e->buf + e->len, op, n);
    e->len += n;
    return true;
  }
  return udpCiPutU8(e, 10, cid);
}

bool udpCiAddTagStr(UdpCheckinEnc* e, uint8_t tag, const char* s, size_t maxLen) {
  if (!s || !s[0] || e->overflow) return false;
  size_t n = strlen(s);
  if (n > maxLen) n = maxLen;
  if (n > 255) n = 255;
  if (e->len + 2 + n > e->cap) return false;
  e->buf[e->len++] = tag;
  e->buf[e->len++] = (uint8_t)n;
  memcpy(e->buf + e->len, s, n);
  e->len += n;
  return true;
}

bool udpCiAddTagU16(UdpCheckinEnc* e, uint8_t tag, uint16_t v) {
  if (e->overflow || e->len + 3 > e->cap) return false;
  e->buf[e->len++] = tag;
  putBe16(e->buf + e->len, v);
  e->len += 2;
  return true;
}

bool udpCiAddTagLongStr(UdpCheckinEnc* e, uint8_t tag, const char* s, size_t maxLen) {
  if (!s || !s[0] || e->overflow) return false;
  size_t n = strlen(s);
  if (n > maxLen) n = maxLen;
  if (e->len + 3 + n > e->cap) return false;
  e->buf[e->len++] = tag;
  putBe16(e->buf + e->len, (uint16_t)n);
  e->len += 2;  // FIX: advance past the 2-byte big-endian length before copying payload
  memcpy(e->buf + e->len, s, n);
  e->len += n;
  return true;
}

typedef struct {
  uint8_t id;
  const char* name;
  uint8_t width;      // 1=u8, 2=i16/u16, 4=u32
  uint8_t isSigned;
  double scale;
  int32_t threshold;  // delta threshold in scaled units
} UdpSensSpec;

static const UdpSensSpec kSensSpecs[] = {
  {UDP_SENS_TEMPERATURE,     "temperature",     2, 1, 100.0,  20},  // 0.20 C
  {UDP_SENS_HUMIDITY,        "humidity",        2, 0, 10.0,   10},  // 1.0 %
  {UDP_SENS_PRESSURE,        "pressure",        2, 0, 10.0,    5},  // 0.5 hPa
  {UDP_SENS_ALTITUDE,        "altitude",        2, 1, 1.0,     2},  // 2 m
  {UDP_SENS_VOLTAGE,         "voltage",         2, 0, 100.0,   5},  // 0.05 V
  {UDP_SENS_CURRENT,         "current",         2, 1, 1000.0,  5},  // 0.005 A
  {UDP_SENS_POWER,           "power",           2, 0, 1000.0, 10},  // 0.010 W
  {UDP_SENS_MCU_TEMPERATURE, "mcu_temperature", 2, 1, 100.0,  20},  // 0.20 C
  {UDP_SENS_LUMINOSITY,      "luminosity",      2, 0, 1.0,    10},
  {UDP_SENS_PERCENTAGE,      "percentage",      1, 0, 1.0,     1},
  {UDP_SENS_CONCENTRATION,   "concentration",   2, 0, 1.0,     5},
  {UDP_SENS_DIRECTION,       "direction",       2, 0, 1.0,     5},
  {UDP_SENS_ANALOG,          "analog",          2, 1, 100.0,   5},
  {UDP_SENS_DISTANCE,        "distance",        4, 0, 1000.0, 10},
  {UDP_SENS_ENERGY,          "energy",          4, 0, 1000.0, 10},
  {UDP_SENS_FREQUENCY,       "frequency",       4, 0, 1.0,     1},
  {UDP_SENS_GENERIC,         "generic",         4, 0, 1.0,     1},
};

static const UdpSensSpec* findSensSpec(const char* name, size_t nlen) {
  for (size_t i = 0; i < sizeof(kSensSpecs) / sizeof(kSensSpecs[0]); i++) {
    if (strlen(kSensSpecs[i].name) == nlen && memcmp(kSensSpecs[i].name, name, nlen) == 0) {
      return &kSensSpecs[i];
    }
  }
  return NULL;
}

static bool findPrevSensor(const UdpSensorPrev* prev, uint8_t prevCount, uint8_t id, int32_t* out) {
  if (!prev) return false;
  for (uint8_t i = 0; i < prevCount; i++) {
    if (prev[i].id == id) {
      *out = prev[i].scaled;
      return true;
    }
  }
  return false;
}

bool udpCiAddSensorsBin(UdpCheckinEnc* e, const char* sensorText,
                        const UdpSensorPrev* prev, uint8_t prevCount,
                        UdpSensorPrev* candOut, uint8_t* candCountOut,
                        bool fullResync) {
  if (candCountOut) *candCountOut = 0;
  if (!sensorText || !sensorText[0] || e->overflow) return false;
  if (strncmp(sensorText, "sensors:", 8) == 0) return false;

  uint8_t tmp[256];
  size_t tlen = 0;
  uint8_t sentCount = 0;
  uint8_t candN = 0;

  const char* p = sensorText;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (!*p) break;
    const char* nameStart = p;
    while (*p && *p != '=' && *p != ' ') p++;
    if (*p != '=') {
      while (*p && *p != ' ') p++;
      continue;
    }
    size_t nlen = (size_t)(p - nameStart);
    p++;  // skip '='
    const char* valStart = p;
    while (*p && *p != ' ' && *p != '\r' && *p != '\n') p++;
    size_t vlen = (size_t)(p - valStart);
    if (nlen == 0 || vlen == 0 || vlen >= 24) continue;

    char vbuf[24];
    memcpy(vbuf, valStart, vlen);
    vbuf[vlen] = 0;
    char* endp = NULL;
    double dv = strtod(vbuf, &endp);
    if (endp == vbuf) continue;

    const UdpSensSpec* sp = findSensSpec(nameStart, nlen);
    if (sp) {
      int32_t scaled = (int32_t)llround(dv * sp->scale);
      int32_t oldVal = 0;
      bool havePrev = !fullResync && findPrevSensor(prev, prevCount, sp->id, &oldVal);
      bool changed = !havePrev || labs((long)(scaled - oldVal)) >= sp->threshold;
      if (candOut && candN < UDP_MAX_TRACKED_SENSORS) {
        candOut[candN].id = sp->id;
        candOut[candN].scaled = changed ? scaled : oldVal;
        candN++;
      }
      if (!changed) continue;
      if (tlen + 1 + sp->width > sizeof(tmp)) break;
      tmp[tlen++] = sp->id;
      if (sp->width == 1) {
        tmp[tlen++] = (uint8_t)scaled;
      } else if (sp->width == 2) {
        putBe16(tmp + tlen, (uint16_t)(sp->isSigned ? (int16_t)scaled : (uint16_t)scaled));
        tlen += 2;
      } else {
        putBe32(tmp + tlen, (uint32_t)scaled);
        tlen += 4;
      }
      sentCount++;
    } else if (nlen <= 40) {
      // Custom / prefixed sensor name (e.g. bme280.temperature)
      size_t need = 1 + 1 + nlen + 1 + 4;
      if (tlen + need > sizeof(tmp)) break;
      int32_t scaled = (int32_t)llround(dv * 1000.0);
      tmp[tlen++] = UDP_SENS_CUSTOM;
      tmp[tlen++] = (uint8_t)nlen;
      memcpy(tmp + tlen, nameStart, nlen);
      tlen += nlen;
      tmp[tlen++] = 3;  // 3 decimals
      putBe32(tmp + tlen, (uint32_t)scaled);
      tlen += 4;
      sentCount++;
    }
  }

  if (candCountOut) *candCountOut = candN;
  if (sentCount == 0) return false;
  if (e->len + 2 + tlen > e->cap) return false;
  e->buf[e->len++] = UDP_TAG_SN_BIN;
  e->buf[e->len++] = sentCount;
  memcpy(e->buf + e->len, tmp, tlen);
  e->len += tlen;
  return true;
}

int udpCiFinish(UdpCheckinEnc* e) {
  if (e->overflow || e->len < e->presentOff + 4) return -1;
  putBe32(e->buf + e->presentOff, e->present);
  return (int)e->len;
}
