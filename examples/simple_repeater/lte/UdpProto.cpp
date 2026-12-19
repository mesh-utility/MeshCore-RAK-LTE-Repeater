#include "UdpProto.h"

#include <bearssl_aead.h>
#include <bearssl_block.h>
#include <bearssl_hash.h>
#include <bearssl_hmac.h>
#include <math.h>
#include <string.h>

static inline void putBe16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)(v & 0xFF);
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
  if (!key || !devId || !out) return -1;
  if (ctr > 0xFFFFFFUL) return -1;
  size_t total = UDP_OVERHEAD + ptLen;
  if (total > UDP_MAX_DGRAM || total > outCap) return -1;

  uint8_t devBin[7];
  if (!udpPackId(devId, devBin)) return -1;

  out[0] = UDP_MAGIC;
  out[1] = (uint8_t)((UDP_VERSION << 4) | (op & 0x0F));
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
  if (pkt[0] != UDP_MAGIC || (pkt[1] >> 4) != UDP_VERSION) return -1;

  UdpHeader h;
  memset(&h, 0, sizeof(h));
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

bool udpParseResp(const uint8_t* pt, size_t ptLen, uint8_t* statusOut,
                  UdpCmdItem* cmds, int maxCmds, int* cmdCountOut) {
  if (!pt || ptLen < 1) return false;
  if (statusOut) *statusOut = pt[0];
  if (cmdCountOut) *cmdCountOut = 0;
  if (ptLen == 1) return true;
  uint8_t n = pt[1];
  size_t pos = 2;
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
  out[p++] = dryRun ? 0x01 : 0x00;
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
  e->buf = dst;
  e->cap = dstCap < (UDP_MAX_DGRAM - UDP_OVERHEAD) ? dstCap : (UDP_MAX_DGRAM - UDP_OVERHEAD);
  e->present = 0;
  e->overflow = false;
  if (!e->buf || e->cap < 10) {
    e->len = 0;
    e->overflow = true;
    return;
  }
  e->buf[0] = dryRun ? 0x01 : 0x00;
  putBe32(e->buf + 1, uptimeS);
  e->buf[5] = wake;
  e->len = 10;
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
  memcpy(e->buf + e->len, s, n);
  e->len += n;
  return true;
}

int udpCiFinish(UdpCheckinEnc* e) {
  if (e->overflow || e->len < 10) return -1;
  putBe32(e->buf + 6, e->present);
  return (int)e->len;
}
