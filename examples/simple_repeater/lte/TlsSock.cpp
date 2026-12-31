#include "TlsSock.h"

extern void lteBridgeNoteNetApn(const char* resp);

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------- Pure helpers ----------------

int tsDnsBuildQuery(uint8_t* out, size_t cap, const char* host, uint16_t id) {
  if (!out || !host || !host[0]) return -1;
  size_t hl = strlen(host);
  if (hl > 253 || cap < 12 + hl + 2 + 4) return -1;
  size_t o = 0;
  out[o++] = (uint8_t)(id >> 8);
  out[o++] = (uint8_t)id;
  out[o++] = 0x01;  // RD
  out[o++] = 0x00;
  out[o++] = 0; out[o++] = 1;  // QDCOUNT
  out[o++] = 0; out[o++] = 0;
  out[o++] = 0; out[o++] = 0;
  out[o++] = 0; out[o++] = 0;
  const char* p = host;
  while (*p) {
    const char* dot = strchr(p, '.');
    size_t l = dot ? (size_t)(dot - p) : strlen(p);
    if (l == 0 || l > 63) return -1;
    out[o++] = (uint8_t)l;
    memcpy(out + o, p, l);
    o += l;
    if (!dot) break;
    p = dot + 1;
    if (!*p) break;  // trailing dot
  }
  out[o++] = 0;
  out[o++] = 0; out[o++] = 1;  // QTYPE A
  out[o++] = 0; out[o++] = 1;  // QCLASS IN
  return (int)o;
}

static bool dnsSkipName(const uint8_t* m, size_t n, size_t* off) {
  size_t o = *off;
  for (int guard = 0; guard < 128; guard++) {
    if (o >= n) return false;
    uint8_t l = m[o];
    if ((l & 0xC0) == 0xC0) {
      if (o + 2 > n) return false;
      *off = o + 2;
      return true;
    }
    if (l & 0xC0) return false;
    o += 1;
    if (l == 0) {
      *off = o;
      return true;
    }
    o += l;
  }
  return false;
}

bool tsDnsParseA(const uint8_t* m, size_t n, uint16_t id, char* ip, size_t ipCap) {
  if (!m || n < 12 || !ip || ipCap < 8) return false;
  if ((uint16_t)((m[0] << 8) | m[1]) != id) return false;
  if (!(m[2] & 0x80)) return false;       // not a response
  if ((m[3] & 0x0F) != 0) return false;   // RCODE
  unsigned qd = (unsigned)((m[4] << 8) | m[5]);
  unsigned an = (unsigned)((m[6] << 8) | m[7]);
  size_t o = 12;
  for (unsigned i = 0; i < qd; i++) {
    if (!dnsSkipName(m, n, &o)) return false;
    o += 4;
    if (o > n) return false;
  }
  for (unsigned i = 0; i < an; i++) {
    if (!dnsSkipName(m, n, &o)) return false;
    if (o + 10 > n) return false;
    unsigned type = (unsigned)((m[o] << 8) | m[o + 1]);
    unsigned cls = (unsigned)((m[o + 2] << 8) | m[o + 3]);
    unsigned rdl = (unsigned)((m[o + 8] << 8) | m[o + 9]);
    o += 10;
    if (o + rdl > n) return false;
    if (type == 1 && cls == 1 && rdl == 4) {
      snprintf(ip, ipCap, "%u.%u.%u.%u", m[o], m[o + 1], m[o + 2], m[o + 3]);
      return true;
    }
    o += rdl;
  }
  return false;
}

int tsHttpBodyOffset(const char* r, size_t n) {
  if (!r) return -1;
  for (size_t i = 0; i + 3 < n; i++) {
    if (r[i] == '\r' && r[i + 1] == '\n' && r[i + 2] == '\r' && r[i + 3] == '\n') return (int)(i + 4);
  }
  return -1;
}

int tsHttpStatus(const char* r, size_t n) {
  if (!r || n < 12 || strncmp(r, "HTTP/1.", 7) != 0) return -1;
  const char* p = r + 8;
  if (*p != ' ') return -1;
  p++;
  if (!isdigit((unsigned char)p[0]) || !isdigit((unsigned char)p[1]) || !isdigit((unsigned char)p[2])) return -1;
  return (p[0] - '0') * 100 + (p[1] - '0') * 10 + (p[2] - '0');
}

bool tsHttpHeader(const char* r, size_t n, const char* name, char* out, size_t cap) {
  if (!r || !name || !out || cap == 0) return false;
  out[0] = 0;
  int body = tsHttpBodyOffset(r, n);
  size_t end = body < 0 ? n : (size_t)body;
  size_t nl = strlen(name);
  size_t i = 0;
  // skip the status line
  while (i < end && r[i] != '\n') i++;
  i++;
  while (i < end) {
    size_t ls = i;
    while (i < end && r[i] != '\n') i++;
    size_t le = i;  // at '\n' or end
    if (le > ls && r[le - 1] == '\r') le--;
    i++;
    if (le - ls > nl && r[ls + nl] == ':') {
      bool eq = true;
      for (size_t k = 0; k < nl; k++) {
        if (tolower((unsigned char)r[ls + k]) != tolower((unsigned char)name[k])) {
          eq = false;
          break;
        }
      }
      if (!eq) continue;
      size_t v = ls + nl + 1;
      while (v < le && (r[v] == ' ' || r[v] == '\t')) v++;
      size_t len = le - v;
      if (len >= cap) len = cap - 1;
      memcpy(out, r + v, len);
      out[len] = 0;
      return true;
    }
  }
  return false;
}

static bool isChunked(const char* r, size_t n) {
  char te[32];
  if (!tsHttpHeader(r, n, "Transfer-Encoding", te, sizeof(te))) return false;
  for (char* c = te; *c; c++) *c = (char)tolower((unsigned char)*c);
  return strstr(te, "chunked") != nullptr;
}

int tsHttpComplete(const char* r, size_t n) {
  int body = tsHttpBodyOffset(r, n);
  if (body < 0) return 0;
  int st = tsHttpStatus(r, n);
  if (st == 204 || st == 304 || (st >= 100 && st < 200)) return 1;
  char cl[16];
  if (tsHttpHeader(r, n, "Content-Length", cl, sizeof(cl))) {
    unsigned long want = strtoul(cl, nullptr, 10);
    return (n - (size_t)body) >= want ? 1 : 0;
  }
  if (isChunked(r, n)) {
    // Ends with the zero chunk and its blank line.
    if (n - (size_t)body >= 5 && memcmp(r + n - 5, "0\r\n\r\n", 5) == 0) return 1;
    return 0;
  }
  return 0;  // ends at connection close
}

size_t tsHttpDechunk(char* r, size_t n) {
  if (!r || !isChunked(r, n)) return n;
  int body = tsHttpBodyOffset(r, n);
  if (body < 0) return n;
  size_t in = (size_t)body, out = (size_t)body;
  while (in < n) {
    char* e = nullptr;
    unsigned long sz = strtoul(r + in, &e, 16);
    if (!e || e == r + in) break;
    const char* crlf = strstr(r + in, "\r\n");
    if (!crlf) break;
    in = (size_t)(crlf - r) + 2;
    if (sz == 0) break;
    if (in + sz > n) sz = n - in;
    memmove(r + out, r + in, sz);
    out += sz;
    in += sz;
    if (in + 2 <= n && r[in] == '\r' && r[in + 1] == '\n') in += 2;
  }
  r[out] = 0;
  return out;
}

void tsReqTo10(char* req, size_t len) {
  if (!req) return;
  for (size_t i = 0; i + 10 <= len; i++) {
    if (req[i] == '\r' || req[i] == '\n') return;
    if (memcmp(req + i, " HTTP/1.1\r", 10) == 0) {
      req[i + 8] = '0';
      return;
    }
  }
}

// ---------------- Device side ----------------
#if defined(ARDUINO) && defined(LTE_CHECKIN)
#include <Arduino.h>
#include <bearssl.h>
#include <helpers/nrf52/BG77Modem.h>
#include <nrf_soc.h>
#include <nrf_sdm.h>
#include "ModemPolicy.h"
#include "PdpPolicy.h"
#include "DnsLookup.h"
#include "TlsAnchors.h"

namespace {

const int kUdpId = 5;
const int kTcpId = 6;

struct TlsMem {
  br_ssl_client_context cc;
  br_x509_minimal_context xc;
  unsigned char io[BR_SSL_BUFSIZE_MONO];
};

BG77Modem* gM = nullptr;
TlsSockJob* gJ = nullptr;
volatile bool gActive = false;
uint32_t gT0 = 0;

using St = BG77Modem::Status;

bool overLimit() { return (uint32_t)(millis() - gT0) > gJ->limitMs; }

// pdpdeact watch: on while a DNS lookup runs. The network dropping the context (+QIURC "pdpdeact")
// ends the command in flight at once (result Timeout) instead of waiting out its timeout.
bool gWatchPdp = false;
uint16_t gPdpBase = 0;  // pdpDeactSeq() when the context came up (or when the job started)

St waitSt() {
  for (;;) {
    gM->poll();
    St s = gM->takeStatus();
    if (s != St::Pending && s != St::None) return s;
    if (gWatchPdp && gM->pdpDeactSeq() != gPdpBase) {
      gM->cancelAt();
      gM->takeStatus();
      // Keep reading for a moment: URCs are still noted for the check-in loop, and a late reply to the
      // cancelled command lands in the Ready state, where it is ignored.
      for (int i = 0; i < 30; i++) {
        gM->poll();
        vTaskDelay(pdMS_TO_TICKS(10));
      }
      return St::Timeout;
    }
    vTaskDelay(1);
  }
}

St at(const char* cmd, uint32_t ms) {
  if (!gM->startAt(cmd, ms)) return St::Error;
  return waitSt();
}

St atUrc(const char* cmd, uint32_t ms, const char* urc) {
  if (!gM->startAtUrc(cmd, ms, urc)) return St::Error;
  return waitSt();
}

// QIRD into dst. Returns bytes read (0 = nothing buffered) or -1.
int qird(int id, uint8_t* dst, size_t cap, uint32_t ms = 10000UL) {
  if (cap > 1500) cap = 1500;
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "AT+QIRD=%d,%u", id, (unsigned)cap);
  if (!gM->startCaptureKey(cmd, dst, (uint16_t)cap, ms, "+QIRD:")) return -1;
  St s = waitSt();
  if (s != St::Ok) return -1;
  return (int)gM->captureLen();
}

bool sendHex(int id, const uint8_t* d, size_t n, uint32_t sendMs = 30000UL) {
  static const char hx[] = "0123456789ABCDEF";
  char cmd[32 + 512 + 4];
  while (n) {
    size_t k = n > 256 ? 256 : n;
    int o = snprintf(cmd, sizeof(cmd), "AT+QISENDEX=%d,\"", id);
    for (size_t i = 0; i < k; i++) {
      cmd[o++] = hx[d[i] >> 4];
      cmd[o++] = hx[d[i] & 15];
    }
    cmd[o++] = '"';
    cmd[o] = 0;
    if (atUrc(cmd, sendMs, "SEND OK") != St::Urc) return false;
    d += k;
    n -= k;
  }
  return true;
}

void closeSock(int id, uint32_t ms = 8000UL) {
  char cmd[24];
  snprintf(cmd, sizeof(cmd), "AT+QICLOSE=%d,5", id);
  at(cmd, ms);
}

// "+QIOPEN: <id>,<err>"
int openErr(int id) {
  char key[20];
  snprintf(key, sizeof(key), "+QIOPEN: %d,", id);
  const char* p = strstr(gM->response(), key);
  if (!p) return -1;
  return atoi(p + strlen(key));
}

bool fail(const char* why) {
  snprintf(gJ->why, sizeof(gJ->why), "%s", why);
  return false;
}

bool networkDns(char* d1, size_t c1, char* d2, size_t c2, uint32_t ms = 8000UL) {
  d1[0] = d2[0] = 0;
  if (at("AT+CGCONTRDP=1", ms) != St::Ok) return false;
  lteParseContRdpDns(gM->response(), d1, c1, d2, c2);
  lteBridgeNoteNetApn(gM->response());  // beta.3: remember the network APN for lte status (display only)
  return d1[0] != 0;
}

// The modem side of one DNS round (DnsLookup.h runs the control flow and the deadline).
struct DnsOps {
  uint8_t* buf;   // query, then the reply is read into rx
  size_t cap;
  int ql = 0;
  uint16_t id = 0;
  uint32_t now() { return millis(); }
  bool pdpDeact() { return gM->pdpDeactSeq() != gPdpBase; }
  bool networkDns(uint32_t ms, char* d1, size_t c1, char* d2, size_t c2) { return ::networkDns(d1, c1, d2, c2, ms); }
  void closeUdp(uint32_t ms) { closeSock(kUdpId, ms); }
  bool openUdp(const char* server, uint32_t ms) {
    id = (uint16_t)(micros() ^ (millis() << 3));
    ql = tsDnsBuildQuery(buf, cap, gJ->host, id);
    if (ql < 0) return false;
    char cmd[80];
    snprintf(cmd, sizeof(cmd), "AT+QIOPEN=1,%d,\"UDP\",\"%s\",53,0,0", kUdpId, server);
    char urc[20];
    snprintf(urc, sizeof(urc), "+QIOPEN: %d,", kUdpId);
    if (atUrc(cmd, ms, urc) != St::Urc || openErr(kUdpId) != 0) return false;
    snprintf(gJ->dns, sizeof(gJ->dns), "%s", server);  // kept only if the lookup then succeeds
    return true;
  }
  bool sendQuery(uint32_t ms) { return ql > 0 && sendHex(kUdpId, buf, (size_t)ql, ms); }
  int readAnswer(uint32_t ms) {
    static uint8_t rx[600];
    int got = qird(kUdpId, rx, sizeof(rx), ms);
    if (got < 0) return -1;
    if (got == 0) return 0;
    return tsDnsParseA(rx, (size_t)got, id, gJ->ip, sizeof(gJ->ip)) ? 1 : -1;
  }
  void pause(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
};

// One lookup round: AT+CGCONTRDP, then both network DNS servers, under ONE 15 s deadline with the
// pdpdeact watch on. d1/d2 get the network's servers. Sets gJ->why. *leftMs: budget left.
// DNS comes only from the network (CGCONTRDP): no public server, no cached address.
int dnsRound(char* d1, size_t c1, char* d2, size_t c2, int attempts, uint32_t* leftMs) {
  static uint8_t q[300];
  DnsOps ops;
  ops.buf = q;
  ops.cap = sizeof(q);
  d1[0] = d2[0] = 0;
  gWatchPdp = true;
  int oc = lteDnsRound(ops, LTE_DNS_FIRST_CAP_MS, attempts, d1, c1, d2, c2, leftMs);
  gWatchPdp = false;
  if (oc == LTE_DNS_OK) {
    gJ->why[0] = 0;
  } else if (oc == LTE_DNS_PDPDEACT) {
    fail("dns pdpdeact");
  } else if (oc == LTE_DNS_NO_SERVER) {
    fail("no network dns");
  } else if (oc == LTE_DNS_UDP_OPEN) {
    fail("dns udp open");
  } else {
    fail("dns no answer");
  }
  if (oc != LTE_DNS_OK) gJ->dns[0] = 0;
  return oc;
}

// After a lookup miss: is the modem registered right now (CEREG 1/5)? Then the settle rounds are
// skipped (lteDnsSettleWorth) and the caller rebuilds the context at once.
bool regNowOk(uint32_t leftMs) {
  if (overLimit()) return true;  // no time to settle either way
  uint32_t ms = leftMs < 5000UL ? leftMs : 5000UL;
  int reg = (at("AT+CEREG?", ms) == St::Ok) ? lteParseCeregStat(gM->response()) : -1;
  return !lteDnsSettleWorth(reg);
}

// After a lookup miss. The first lookup on a data context often goes unanswered while the modem is
// still searching again (a carrier change drops registration for 30-60 s) or the bearer is settling.
// Wait for registration with the context still up, then the caller looks up again before it tears
// the context down. False: not registered in time, or the context is gone. The caller rebuilds then.
bool dnsSettle() {
  uint32_t t0 = millis();
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(LTE_DNS_SETTLE_PAUSE_MS));
    if (overLimit()) return false;
    if (at("AT+CEREG?", 5000) == St::Ok && lteRegOk(lteParseCeregStat(gM->response()))) break;
    if ((uint32_t)(millis() - t0) >= LTE_DNS_SETTLE_REG_MS) return false;
  }
  return at("AT+QIACT?", 8000) == St::Ok && lteCtxActiveText(gM->response());
}

void seedEntropy(br_ssl_engine_context* eng) {
  uint8_t seed[32];
  size_t got = 0;
  uint8_t en = 0;
  sd_softdevice_is_enabled(&en);
  uint32_t t0 = millis();
  while (got < sizeof(seed) && (uint32_t)(millis() - t0) < 500UL) {
    if (en) {
      uint8_t avail = 0;
      sd_rand_application_bytes_available_get(&avail);
      if (avail) {
        size_t k = avail;
        if (k > sizeof(seed) - got) k = sizeof(seed) - got;
        if (sd_rand_application_vector_get(seed + got, (uint8_t)k) == NRF_SUCCESS) got += k;
      }
    } else {
      NRF_RNG->EVENTS_VALRDY = 0;
      NRF_RNG->TASKS_START = 1;
      while (!NRF_RNG->EVENTS_VALRDY) {
      }
      seed[got++] = (uint8_t)NRF_RNG->VALUE;
      NRF_RNG->TASKS_STOP = 1;
    }
    if (got < sizeof(seed)) vTaskDelay(1);
  }
  uint32_t mix[2] = {micros(), millis()};
  br_ssl_engine_inject_entropy(eng, seed, got);
  br_ssl_engine_inject_entropy(eng, mix, sizeof(mix));
}

void clientInit(TlsMem* m) {
  static const uint16_t suites[] = {
      BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
      BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,       BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
  };
  br_ssl_client_context* cc = &m->cc;
  br_x509_minimal_context* xc = &m->xc;
  br_ssl_client_zero(cc);
  br_ssl_engine_set_versions(&cc->eng, BR_TLS12, BR_TLS12);
  br_ssl_engine_set_suites(&cc->eng, suites, sizeof(suites) / sizeof(suites[0]));
  br_x509_minimal_init(xc, &br_sha256_vtable, kTlsTAs, kTlsTAsNum);
  br_ssl_engine_set_hash(&cc->eng, br_sha1_ID, &br_sha1_vtable);
  br_ssl_engine_set_hash(&cc->eng, br_sha256_ID, &br_sha256_vtable);
  br_ssl_engine_set_hash(&cc->eng, br_sha384_ID, &br_sha384_vtable);
  br_ssl_engine_set_hash(&cc->eng, br_sha512_ID, &br_sha512_vtable);
  br_x509_minimal_set_hash(xc, br_sha1_ID, &br_sha1_vtable);
  br_x509_minimal_set_hash(xc, br_sha256_ID, &br_sha256_vtable);
  br_x509_minimal_set_hash(xc, br_sha384_ID, &br_sha384_vtable);
  br_x509_minimal_set_hash(xc, br_sha512_ID, &br_sha512_vtable);
  br_x509_minimal_set_rsa(xc, br_rsa_i31_pkcs1_vrfy);
  br_x509_minimal_set_ecdsa(xc, &br_ec_all_m31, br_ecdsa_i31_vrfy_asn1);
  br_ssl_engine_set_x509(&cc->eng, &xc->vtable);
  br_ssl_engine_set_ec(&cc->eng, &br_ec_all_m31);
  br_ssl_engine_set_rsavrfy(&cc->eng, br_rsa_i31_pkcs1_vrfy);
  br_ssl_engine_set_ecdsa(&cc->eng, br_ecdsa_i31_vrfy_asn1);
  br_ssl_engine_set_prf_sha256(&cc->eng, &br_tls12_sha256_prf);
  br_ssl_engine_set_prf_sha384(&cc->eng, &br_tls12_sha384_prf);
  br_ssl_engine_set_default_aes_gcm(&cc->eng);
  br_ssl_engine_set_default_chapol(&cc->eng);
  br_ssl_engine_set_buffer(&cc->eng, m->io, sizeof(m->io), 0);
  uint32_t ep = gJ->epoch;
  br_x509_minimal_set_time(xc, (uint32_t)(ep / 86400UL) + 719528UL, ep % 86400UL);
}

bool tcpClosed() {
  char cmd[24];
  snprintf(cmd, sizeof(cmd), "AT+QISTATE=1,%d", kTcpId);
  if (at(cmd, 5000) != St::Ok) return false;
  char key[16];
  snprintf(key, sizeof(key), "+QISTATE: %d,", kTcpId);
  const char* p = strstr(gM->response(), key);
  if (!p) return true;
  // +QISTATE: <id>,"TCP","ip",port,local,<state>,...
  int commas = 0;
  for (; *p && commas < 5; p++) {
    if (*p == ',') commas++;
  }
  return atoi(p) != 2;
}

// ---- streaming HTTP reader. Keeps the status line and only the headers we use. ----
struct HttpRd {
  int phase;  // 0 status line, 1 headers, 2 body
  size_t lineStart;
  bool skip;
  bool named;
  bool sink;
  int fh;
  bool haveCl;
  uint32_t cl;
  uint32_t bodyN;
};

bool wantedHeader(const char* n, size_t len) {
  static const char* const names[] = {"location", "content-length", "transfer-encoding"};
  for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
    if (strlen(names[k]) != len) continue;
    size_t i = 0;
    for (; i < len; i++) {
      if (tolower((unsigned char)n[i]) != names[k][i]) break;
    }
    if (i == len) return true;
  }
  return false;
}

bool ufsOpen(HttpRd* h) {
  char cmd[80];
  snprintf(cmd, sizeof(cmd), "AT+QFOPEN=\"UFS:%s\",1", gJ->ufsFile);
  if (at(cmd, 10000) != St::Ok) return false;
  const char* p = strstr(gM->response(), "+QFOPEN:");
  if (!p) return false;
  h->fh = atoi(p + 8);
  return true;
}

void ufsClose(HttpRd* h) {
  if (h->fh < 0) return;
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "AT+QFCLOSE=%d", h->fh);
  at(cmd, 10000);
  h->fh = -1;
}

bool ufsWrite(HttpRd* h, const uint8_t* d, size_t n) {
  while (n) {
    size_t k = n > 1024 ? 1024 : n;
    char cmd[48];
    snprintf(cmd, sizeof(cmd), "AT+QFWRITE=%d,%u,10", h->fh, (unsigned)k);
    if (at(cmd, 10000) != St::Connect) return false;
    if (!gM->startRaw(d, k, 15000, nullptr)) return false;
    if (waitSt() != St::Ok) return false;
    if (!strstr(gM->response(), "+QFWRITE:")) return false;
    d += k;
    n -= k;
  }
  return true;
}

// Feed decrypted bytes. Returns false on a hard error (why set). done is set when the body is complete.
bool feedApp(HttpRd* h, const uint8_t* b, size_t n, size_t* rl, bool* done) {
  for (size_t i = 0; i < n; i++) {
    if (h->phase < 2) {
      char c = (char)b[i];
      if (h->skip) {
        if (c == '\n') {
          h->skip = false;
          h->lineStart = *rl;
        }
        continue;
      }
      if (*rl + 1 >= gJ->respCap) {
        gJ->truncated = true;
        if (c == '\n') h->lineStart = *rl;
        continue;
      }
      gJ->resp[(*rl)++] = c;
      gJ->resp[*rl] = 0;
      if (c == ':' && !h->named && h->phase == 1) {
        if (!wantedHeader(gJ->resp + h->lineStart, *rl - 1 - h->lineStart)) {
          *rl = h->lineStart;
          gJ->resp[*rl] = 0;
          h->skip = true;
        } else {
          h->named = true;
        }
        continue;
      }
      if (c != '\n') continue;
      size_t len = *rl - h->lineStart;
      h->named = false;
      if (h->phase == 0) {
        h->phase = 1;
      } else if (len <= 2) {
        h->phase = 2;
        gJ->status = tsHttpStatus(gJ->resp, *rl);
        char v[16];
        if (tsHttpHeader(gJ->resp, *rl, "Content-Length", v, sizeof(v))) {
          h->haveCl = true;
          h->cl = (uint32_t)strtoul(v, nullptr, 10);
        }
        if (gJ->ufsFile && gJ->status == 200) {
          if (!ufsOpen(h)) return fail("ufs open");
          h->sink = true;
        }
        if (gJ->status >= 0 && (gJ->status == 204 || gJ->status == 304 || (gJ->status < 200 && gJ->status >= 100))) *done = true;
        if (h->haveCl && h->cl == 0) *done = true;
        h->lineStart = *rl;
        continue;
      }
      h->lineStart = *rl;
      continue;
    }
    // body
    size_t k = n - i;
    if (h->haveCl && k > h->cl - h->bodyN) k = h->cl - h->bodyN;
    if (h->sink) {
      if (!ufsWrite(h, b + i, k)) return fail("ufs write");
    } else {
      size_t room = (size_t)gJ->respCap - 1 - *rl;
      size_t t = k < room ? k : room;
      if (t < k) gJ->truncated = true;
      memcpy(gJ->resp + *rl, b + i, t);
      *rl += t;
      gJ->resp[*rl] = 0;
    }
    h->bodyN += (uint32_t)k;
    gJ->bodyLen = h->bodyN;
    if (!h->sink && !h->haveCl && tsHttpComplete(gJ->resp, *rl) == 1) {
      *done = true;  // chunked body finished
      return true;
    }
    if (h->haveCl && h->bodyN >= h->cl) {
      *done = true;
      return true;
    }
    i += k - 1;
  }
  return true;
}

bool runTls(TlsMem* m) {
  br_ssl_engine_context* eng = &m->cc.eng;
  clientInit(m);
  seedEntropy(eng);
  if (!br_ssl_client_reset(&m->cc, gJ->host, 0)) return fail("tls reset");
  uint32_t tHs = millis();
  bool hsDone = false;
  size_t reqOff = 0;
  size_t rl = 0;
  uint32_t lastData = millis();
  uint32_t lastState = millis();
  gJ->resp[0] = 0;
  HttpRd rd;
  memset(&rd, 0, sizeof(rd));
  rd.fh = -1;
  bool bodyDone = false;
  bool ok = true;
  for (;;) {
    if (overLimit()) {
      ok = fail(hsDone ? "tls read timeout" : "tls handshake timeout");
      break;
    }
    unsigned st = br_ssl_engine_current_state(eng);
    if (st == BR_SSL_CLOSED) {
      int err = br_ssl_engine_last_error(eng);
      gJ->tlsErr = err;
      if (err == BR_ERR_OK && rd.phase == 2) break;
      if (rd.phase == 2 && !rd.haveCl) break;  // body ends at the connection close
      char w[40];
      snprintf(w, sizeof(w), "tls err %d", err);
      ok = fail(w);
      break;
    }
    if (!hsDone && (st & (BR_SSL_SENDAPP | BR_SSL_RECVAPP))) {
      hsDone = true;
      gJ->tlsMs = millis() - tHs;
    }
    if (st & BR_SSL_SENDREC) {
      size_t n = 0;
      unsigned char* b = br_ssl_engine_sendrec_buf(eng, &n);
      if (!sendHex(kTcpId, b, n)) {
        // The server may close right after the response (the reply to our close_notify can fail).
        if (bodyDone) break;
        ok = fail(hsDone ? "tcp send" : "tcp send in handshake");
        break;
      }
      br_ssl_engine_sendrec_ack(eng, n);
      continue;
    }
    if (st & BR_SSL_RECVAPP) {
      size_t n = 0;
      unsigned char* b = br_ssl_engine_recvapp_buf(eng, &n);
      if (!feedApp(&rd, b, n, &rl, &bodyDone)) {
        ok = false;
        break;
      }
      br_ssl_engine_recvapp_ack(eng, n);
      lastData = millis();
      if (bodyDone) break;
      continue;
    }
    if ((st & BR_SSL_SENDAPP) && reqOff < gJ->reqLen) {
      size_t n = 0;
      unsigned char* b = br_ssl_engine_sendapp_buf(eng, &n);
      size_t k = gJ->reqLen - reqOff;
      if (k > n) k = n;
      memcpy(b, gJ->req + reqOff, k);
      br_ssl_engine_sendapp_ack(eng, k);
      reqOff += k;
      if (reqOff >= gJ->reqLen) br_ssl_engine_flush(eng, 0);
      continue;
    }
    if (st & BR_SSL_RECVREC) {
      size_t n = 0;
      unsigned char* b = br_ssl_engine_recvrec_buf(eng, &n);
      int got = qird(kTcpId, b, n);
      if (got < 0) {
        ok = fail("tcp read");
        break;
      }
      if (got > 0) {
        br_ssl_engine_recvrec_ack(eng, (size_t)got);
        lastData = millis();
        continue;
      }
      uint32_t now = millis();
      if ((uint32_t)(now - lastData) > 3000UL && (uint32_t)(now - lastState) > 3000UL) {
        lastState = now;
        if (tcpClosed()) {
          if (rd.phase == 2 && !rd.haveCl) break;
          ok = fail(hsDone ? "tcp closed" : "tcp closed in handshake");
          break;
        }
      }
      vTaskDelay(pdMS_TO_TICKS(120));
      continue;
    }
    vTaskDelay(1);
  }
  ufsClose(&rd);
  if (ok && rd.phase == 2 && !bodyDone && rd.haveCl && rd.bodyN < rd.cl) ok = fail("short body");
  if (!ok) return false;
  if (rd.phase < 2) return fail("http no headers");
  if (!rd.sink) rl = tsHttpDechunk(gJ->resp, rl);
  gJ->respLen = (uint16_t)rl;
  gJ->status = tsHttpStatus(gJ->resp, rl);
  if (gJ->status <= 0) return fail("http no status");
  return true;
}

void jobBody() {
  TlsSockJob* j = gJ;
  j->status = 0;
  j->respLen = 0;
  j->truncated = false;
  j->why[0] = 0;
  j->dns[0] = 0;
  j->ip[0] = 0;
  j->dnsMs = j->tcpMs = j->tlsMs = 0;
  j->tlsErr = 0;
  j->bodyLen = 0;
  j->rebuilt = false;
  if (!j->udpMode && j->epoch < 1700000000UL) {
    fail("clock not set");
    return;
  }
  // 1. Network DNS servers (CGCONTRDP), then the lookup: one 15 s deadline for the whole round, and a
  // pdpdeact ends it at once. The context's pdpdeact count is the one the check-in took when the
  // context came up (j->pdpSeqValid), else the count now.
  gPdpBase = j->pdpSeqValid ? j->pdpSeq0 : gM->pdpDeactSeq();
  // The network already dropped this context (pdpdeact since it came up): no lookup round into it.
  // The job rebuilds it when allowed, else the caller does.
  bool stale = ltePdpStale(gPdpBase, gM->pdpDeactSeq());
  char d1[20], d2[20];
  d1[0] = d2[0] = 0;
  uint32_t t = millis();
  {
    uint32_t left = 0;
    int oc = LTE_DNS_PDPDEACT;
    if (stale) fail("dns pdpdeact");
    else oc = dnsRound(d1, sizeof(d1), d2, sizeof(d2), 2, &left);
    if (oc == LTE_DNS_NO_SERVER) return;  // why: no network dns
    bool ok = (oc == LTE_DNS_OK);
    // A miss with the budget spent, or after pdpdeact: the context is bad, rebuild now. Registered
    // with no answer is a dead bearer too. Only a modem still searching settles first.
    for (int r = 0; !ok && lteDnsMissCheckReg(oc, left) && !regNowOk(left) &&
                    lteDnsSettleAgain(r, (uint32_t)(millis() - gT0), j->limitMs);
         r++) {
      if (!dnsSettle()) break;
      oc = dnsRound(d1, sizeof(d1), d2, sizeof(d2), 1, &left);
      ok = (oc == LTE_DNS_OK);
      if (oc == LTE_DNS_NO_SERVER) break;
    }
    if (!ok && j->allowRebuild && !overLimit()) {
      // A carrier change can leave the data context without traffic. Rebuild it once (no modem restart).
      j->rebuilt = true;
      bool probed = (at("AT+QIACT?", 8000) == St::Ok);
      bool active = probed && lteCtxActiveText(gM->response());
      if (lteRebuildPlan(probed, active) == LTE_PDP_DEACT_ACT) at("AT+QIDEACT=1", 40000);
      if (at("AT+QIACT=1", 60000) != St::Ok) {
        fail("pdp rebuild");
        return;
      }
      vTaskDelay(pdMS_TO_TICKS(2000));
      gPdpBase = gM->pdpDeactSeq();  // the new context
      oc = dnsRound(d1, sizeof(d1), d2, sizeof(d2), 2, &left);
      ok = (oc == LTE_DNS_OK);
      // The new context: settle only while the modem is searching.
      for (int r = 0; !ok && oc != LTE_DNS_NO_SERVER && lteDnsMissCheckReg(oc, left) && !regNowOk(left) &&
                      lteDnsSettleAgain(r, (uint32_t)(millis() - gT0), j->limitMs);
           r++) {
        if (!dnsSettle()) break;
        oc = dnsRound(d1, sizeof(d1), d2, sizeof(d2), 1, &left);
        ok = (oc == LTE_DNS_OK);
      }
    }
    if (!ok) return;
  }
  j->why[0] = 0;  // the first server may have failed before the second answered
  j->dnsMs = millis() - t;
  if (j->udpMode) {
    // 2u. UDP datagram exchange to the fresh network-DNS address (no cached IP).
    t = millis();
    uint16_t port = j->udpPort ? j->udpPort : 443;
    uint32_t rxLim = j->udpRxTimeoutMs ? j->udpRxTimeoutMs : 6000UL;
    closeSock(kUdpId, 2000);
    char ucmd[88];
    snprintf(ucmd, sizeof(ucmd), "AT+QIOPEN=1,%d,\"UDP\",\"%s\",%u,0,0", kUdpId, j->ip, (unsigned)port);
    char uurc[20];
    snprintf(uurc, sizeof(uurc), "+QIOPEN: %d,", kUdpId);
    if (atUrc(ucmd, 15000, uurc) != St::Urc) {
      closeSock(kUdpId, 2000);
      fail("udp open timeout");
      return;
    }
    int oe = openErr(kUdpId);
    if (oe != 0) {
      closeSock(kUdpId, 2000);
      char w[32];
      snprintf(w, sizeof(w), "udp open %d", oe);
      fail(w);
      return;
    }
    if (!sendHex(kUdpId, (const uint8_t*)j->req, j->reqLen, 10000UL)) {
      closeSock(kUdpId, 2000);
      fail("udp send");
      return;
    }
    uint32_t rxT0 = millis();
    int got = 0;
    while ((uint32_t)(millis() - rxT0) < rxLim && !overLimit()) {
      got = qird(kUdpId, (uint8_t*)j->resp, j->respCap, 3000UL);
      if (got > 0) break;
      if (got < 0) {
        fail("udp read");
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(120));
    }
    closeSock(kUdpId, 2000);
    j->tcpMs = millis() - t;
    if (got > 0) {
      j->respLen = (uint16_t)got;
      j->status = 200;
    } else if (!j->why[0]) {
      fail("udp timeout");
    }
    return;
  }
  // 2. TCP to the fresh address.
  t = millis();
  closeSock(kTcpId);
  char cmd[80];
  snprintf(cmd, sizeof(cmd), "AT+QIOPEN=1,%d,\"TCP\",\"%s\",443,0,0", kTcpId, j->ip);
  char urc[20];
  snprintf(urc, sizeof(urc), "+QIOPEN: %d,", kTcpId);
  if (atUrc(cmd, 45000, urc) != St::Urc) {
    closeSock(kTcpId);
    fail("tcp open timeout");
    return;
  }
  int oe = openErr(kTcpId);
  if (oe != 0) {
    closeSock(kTcpId);
    char w[32];
    snprintf(w, sizeof(w), "tcp open %d", oe);
    fail(w);
    return;
  }
  j->tcpMs = millis() - t;
  // 3. TLS + HTTP.
  TlsMem* m = (TlsMem*)malloc(sizeof(TlsMem));
  if (!m) {
    closeSock(kTcpId);
    fail("tls no memory");
    return;
  }
  bool ok = runTls(m);
  free(m);
  closeSock(kTcpId);
  if (!ok && j->status > 0) j->status = 0;
}

void tlsTask(void*) {
  jobBody();
  gJ->totalMs = millis() - gT0;
  gJ->done = true;
  gActive = false;
  vTaskDelete(nullptr);
}

}  // namespace

bool tlsSockActive() { return gActive; }

bool tlsSockStart(BG77Modem* modem, TlsSockJob* job) {
  if (gActive || !modem || !job || !job->req || !job->resp || job->respCap < 64) return false;
  if (!modem->isReady() || modem->isBusy()) return false;
  gM = modem;
  gJ = job;
  job->done = false;
  if (job->limitMs == 0) job->limitMs = 90000UL;
  gT0 = millis();
  gActive = true;
  // BearSSL RSA-4096 / EC verify and the 560-byte hex line need more stack than the app task spares.
  if (xTaskCreate(tlsTask, "tls", 3072, nullptr, TASK_PRIO_LOW, nullptr) != pdPASS) {
    gActive = false;
    snprintf(job->why, sizeof(job->why), "tls task");
    job->status = 0;
    job->done = true;
    return false;
  }
  return true;
}
#endif
