#include "LteOta.h"
#include "OtaReport.h"
#include "OtaFlashWay.h"

#if defined(LTE_OTA) && LTE_OTA

#include "HttpRedirect.h"
#include "OtaFlasher.h"
#include "OtaStaleOpen.h"
#include "OtaDelta.h"
#include "OtaManifest.h"
#include "TlsSock.h"
#include "LteCheckin.h"
#include "LteCliTable.h"
#include "SimDetect.h"
#include "ModemPolicy.h"
#include "PdpPolicy.h"

#ifndef FW_OTA_SEQ
#define FW_OTA_SEQ 0
#endif

#include <Arduino.h>
#include <helpers/nrf52/BG77Modem.h>
#include <nrf.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Bridges implemented in LteCheckin.cpp (same LTE image).
extern BG77Modem& lteBridgeModem();
extern const char* lteBridgeApn();
extern uint16_t lteBridgeBattMv();
extern uint16_t lteBridgeForceBatt(mesh::MainBoard* board);
extern bool lteBridgePhaseIdle();
extern const char* lteBridgeBusyWord();
extern void lteBridgeReleaseIdle();
extern void lteBridgeLastBegin(const char* kind, const char* head);
extern void lteBridgeLastAdd(const char* line);
extern bool lteBridgeSaveCfg();
extern void lteBridgeShutdown();
extern bool lteBridgeReply(char* reply, const char* s);
extern void lteBridgeHoldModem(uint32_t ms);
extern void lteBridgeClearHold();
extern char* lteBridgeUrlBuf();
extern size_t lteBridgeUrlCap();
extern uint8_t* lteBridgeCap();
extern size_t lteBridgeCapCap();
extern uint32_t lteBridgeClockNow();
extern bool lteBridgeCtxFresh();
extern void lteBridgeNoteOtaFailed();
extern bool lteBridgeOtaWaySave(const char* text);
extern bool lteBridgeOtaWayLoad(char* out, size_t cap);

static const uint32_t kSessionMs = 900000UL;
static const int kUrlMax = 255;

// Public release key. The private seed stays offline and is never named here.
static const char kBuiltInPubHex[] = "2f25da45e0c184d1e6540f9386d87bfea9515612e05ba493276385072bbc9f47";
// Rolling channel tags. An explicit lte.ota.url wins over the channel.
static const char kBetaUrl[] =
    "https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/beta/rak-lte.manifest";
static const char kStableUrl[] =
    "https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/stable/rak-lte.manifest";
static_assert(sizeof(kBetaUrl) - 1 <= 255, "beta manifest url");
static_assert(sizeof(kStableUrl) - 1 <= 255, "stable manifest url");
static_assert(sizeof("(default) ") - 1 + sizeof(kStableUrl) - 1 < 160, "default url reply");

static mesh::MainBoard* gBoard = nullptr;
static char gUrl[kUrlMax + 1];
static uint16_t gMinV = 3900;
static uint8_t gPub[32];
static uint8_t gBuiltInPub[32];
static bool gBuiltInReady = false;
static bool gOverride = false;
static bool gStable = false;
static OtaManifest gMan;

static bool gBusy = false;
static bool gAbort = false;
static bool gRegDeniedSeen = false;  // CEREG 3 seen this job (reported only at the deadline)
static bool gPendingDelete = false;

enum class Job : uint8_t { None, Check, Start, Local, Clear, Ls, Rm };
enum class Ph : uint8_t { Power, At, Del, Net, Man, Hash, DeltaHash, Dl, DeltaApply, Local, Ver, Clean };
enum class Pol : uint8_t { Manual, Force, Auto };

static Job gJob = Job::None;
static Ph gPh = Ph::Power;
static Pol gPol = Pol::Manual;
static int gStep = 0;
static int gNetAux = 0;
static int gCpinArmed = 0;
static uint32_t gCpinT0 = 0;
static int gQini = -1;
static SimCpinParse gOtaCpin;
static bool gWait = false;
static uint32_t gWaitUntil = 0;
static uint32_t gT0 = 0;
static int gAtTries = 0;
static bool gPw = false;
static uint32_t gPwT0 = 0;
static int gOtaTlsTry = 0;
static bool gCtxReuse = false;  // this job may use the data context the last check-in left up

static char gPhaseWord[24] = "idle";
static char gResult[96] = "none";
static char gVer[32];
static char gBuild[20];
static char gFile[44];
static int gHops = 0;
static bool gAutoOn = false;
static uint16_t gAutoHours = 24;
static uint32_t gAutoAt = 0;
static bool gAutoHave = false;
static char gAutoLast[48] = "none";
static char gShaHex[65];
static uint8_t gExpect[32];
static bool gHaveSha = false;
static bool gHaveMan = false;
static uint32_t gSize = 0;
static uint32_t gPages = 0;
static uint32_t gOff = 0;
static uint32_t gPage = 0;
static int gHandle = -1;
static int gTry = 0;
static uint16_t gCrc16 = 0xFFFF;
static uint8_t gVec[8];
static bool gHaveVec = false;
static bool gDelBin = false;
static const char kDeltaFile[] = "ota.pat";
// Multi-delta: the manifest URL this job asked for (before redirects), used to fetch
// rak-lte.v2.manifest and to resolve bare delta file names. gV2State: 0 legacy only,
// 1 trying v2, 2 v2 accepted, 3 v2 unusable -> legacy.
static char gManReqUrl[256];
static uint8_t gV2State = 0;
// Delta candidates: slot 0 = legacy delta_* block, slots 1.. = extra d2.. entries.
static uint8_t gCandN = 0;
static uint8_t gCand = 0;
static bool gCandSigBad = false;
static void buildCandidates();
static bool candSigOk(int slot);
static void startCandidateHash();
static bool gDeltaMode = false;
static bool gDeltaTried = false;
// How this job got its image, saved to LittleFS just before flashing (OtaFlashWay.h).
static char gDeltaWhy[kOtaWayReasonMax + 1] = "";
static void saveOtaWay();
static uint32_t gDeltaPatch = 0;
static bool gDelPat = false;
static int gPatHandle = -1;
static uint32_t gPatOff = 0;
static OtaDelta gDelta;
static char gFailWhy[64];
static int gLastTenth = -1;
static char gCmd[200];

struct Sha256 {
  uint32_t s[8];
  uint8_t buf[64];
  uint32_t n;
  uint64_t bits;
};
static Sha256 gSha;
static Sha256 gRun;

static const uint32_t kShaK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void shaInit(Sha256* o) {
  o->s[0] = 0x6a09e667;
  o->s[1] = 0xbb67ae85;
  o->s[2] = 0x3c6ef372;
  o->s[3] = 0xa54ff53a;
  o->s[4] = 0x510e527f;
  o->s[5] = 0x9b05688c;
  o->s[6] = 0x1f83d9ab;
  o->s[7] = 0x5be0cd19;
  o->n = 0;
  o->bits = 0;
}

static void shaBlock(Sha256* o, const uint8_t* p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) |
           p[i * 4 + 3];
  }
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = o->s[0], b = o->s[1], c = o->s[2], d = o->s[3];
  uint32_t e = o->s[4], f = o->s[5], g = o->s[6], h = o->s[7];
  for (int i = 0; i < 64; i++) {
    uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t t1 = h + S1 + ch + kShaK[i] + w[i];
    uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = S0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  o->s[0] += a;
  o->s[1] += b;
  o->s[2] += c;
  o->s[3] += d;
  o->s[4] += e;
  o->s[5] += f;
  o->s[6] += g;
  o->s[7] += h;
}

static void shaUpdate(Sha256* o, const uint8_t* p, size_t n) {
  o->bits += (uint64_t)n * 8u;
  while (n) {
    uint32_t room = 64u - o->n;
    uint32_t take = (n < room) ? (uint32_t)n : room;
    memcpy(o->buf + o->n, p, take);
    o->n += take;
    p += take;
    n -= take;
    if (o->n == 64u) {
      shaBlock(o, o->buf);
      o->n = 0;
    }
  }
}

static void shaFinal(Sha256* o, uint8_t out[32]) {
  uint64_t bits = o->bits;
  o->buf[o->n++] = 0x80;
  if (o->n > 56u) {
    while (o->n < 64u) o->buf[o->n++] = 0;
    shaBlock(o, o->buf);
    o->n = 0;
  }
  while (o->n < 56u) o->buf[o->n++] = 0;
  for (int i = 7; i >= 0; i--) o->buf[o->n++] = (uint8_t)(bits >> (i * 8));
  shaBlock(o, o->buf);
  for (int i = 0; i < 8; i++) {
    out[i * 4] = (uint8_t)(o->s[i] >> 24);
    out[i * 4 + 1] = (uint8_t)(o->s[i] >> 16);
    out[i * 4 + 2] = (uint8_t)(o->s[i] >> 8);
    out[i * 4 + 3] = (uint8_t)o->s[i];
  }
}

static void feedWdt() {
  if (NRF_WDT->RUNSTATUS == 0) return;
  uint32_t en = NRF_WDT->RREN;
  for (uint32_t i = 0; i < 8; i++) {
    if (en & (1u << i)) NRF_WDT->RR[i] = 0x6E524635u;
  }
}

static void copyClip(char* dst, size_t cap, const char* src) {
  if (!dst || !cap) return;
  if (!src) src = "";
  size_t i = 0;
  while (src[i] && i + 1 < cap) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = 0;
}

static void setWord(const char* s) { copyClip(gPhaseWord, sizeof(gPhaseWord), s); }

// Portal check/start received inside a check-in: 0 check, 1 start, -1 none.
// It runs once the check-in has ended and the modem is idle (lteOtaRunDeferred).
static int8_t gDefer = -1;

static void setResult(const char* s) { copyClip(gResult, sizeof(gResult), s ? s : "none"); }

static bool isWord(const char* cmd, const char* lit) {
  size_t n = strlen(lit);
  if (strncmp(cmd, lit, n) != 0) return false;
  return cmd[n] == 0 || cmd[n] == ' ';
}

static bool validName(const char* s) {
  if (!s || !s[0]) return false;
  size_t n = strlen(s);
  if (n > 40) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
  }
  return true;
}

static bool validOtaUrl(const char* u) {
  if (!u || strncmp(u, "https://", 8) != 0) return false;
  size_t n = strlen(u);
  if (n < 12 || n > (size_t)kUrlMax) return false;
  if (u[8] == 0 || u[8] == '/') return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)u[i];
    if (c <= 32 || c >= 127 || c == '"' || c == ' ') return false;
  }
  return true;
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool parseSha(const char* s, uint8_t out[32], char hex[65]) {
  char tmp[65];
  size_t n = 0;
  while (*s && n < 64) {
    if (*s == ' ' || *s == '\r' || *s == '\n' || *s == '\t') {
      s++;
      continue;
    }
    int v = hexVal(*s);
    if (v < 0) return false;
    tmp[n++] = (char)tolower((unsigned char)*s);
    s++;
  }
  while (*s == ' ' || *s == '\r' || *s == '\n' || *s == '\t') s++;
  if (n != 64 || *s) return false;
  tmp[64] = 0;
  for (int i = 0; i < 32; i++) {
    out[i] = (uint8_t)((hexVal(tmp[i * 2]) << 4) | hexVal(tmp[i * 2 + 1]));
  }
  if (hex) memcpy(hex, tmp, 65);
  return true;
}

static void stopJob(const char* phase, const char* result) {
  if (result) setResult(result);
  if (gPol == Pol::Auto) copyClip(gAutoLast, sizeof(gAutoLast), gResult);
  setWord(phase);
  lteBridgeLastBegin("update", gResult);
  Serial.print("lte ota: ");
  Serial.println(gResult);
  lteBridgeClearHold();
  lteBridgeShutdown();
  gBusy = false;
  gAbort = false;
  gJob = Job::None;
  gWait = false;
  gHandle = -1;
  gPatHandle = -1;
  gDeltaMode = false;
  gDelPat = false;
}

static void fail(const char* why) {
  gDelBin = false;
  if (why && strncmp(why, "Err - ", 6) == 0) {
    stopJob("err", why);
    lteBridgeNoteOtaFailed();
    return;
  }
  char line[96];
  snprintf(line, sizeof(line), "update: err %s", why ? why : "fail");
  stopJob("err", line);
  // The result is in the "ota" status field now: have the portal told soon, not at the next scheduled check-in.
  lteBridgeNoteOtaFailed();
}

static char* urlBuf() { return lteBridgeUrlBuf(); }

static size_t urlCap() { return lteBridgeUrlCap(); }

static void succeed() { stopJob("done", nullptr); }

static bool issue(const char* cmd, uint32_t ms) {
  if (!lteBridgeModem().startAt(cmd, ms)) return false;
  gWait = true;
  return true;
}

// Snapshot of the modem text taken before the next AT command clears it.
// httpStageBuf is also the redirect scratch; followRedirect runs only after
// this snapshot has already been parsed.
static void snapResp() {
  copyClip(httpStageBuf(), httpStageCap(), lteBridgeModem().response());
}

static bool otaInSimGate() { return gPh == Ph::Net && gStep <= 1; }

static bool take(BG77Modem::Status* st) {
  if (!gWait) return false;
  snapResp();
  BG77Modem::Status s = lteBridgeModem().takeStatus();
  if (s == BG77Modem::Status::Pending || s == BG77Modem::Status::None) return false;
  gWait = false;
  *st = s;
  if (!otaInSimGate()) {
    SimCpinParse p = simParseCpin(httpStageBuf());
    if (p.cme == 13 || p.cme == 14) {
      fail("sim failure");
      return false;
    }
  }
  return true;
}

static bool spinStatus(uint32_t ms, BG77Modem::Status* st) {
  uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < ms) {
    feedWdt();
    lteBridgeModem().poll();
    snapResp();
    BG77Modem::Status s = lteBridgeModem().takeStatus();
    if (s != BG77Modem::Status::Pending && s != BG77Modem::Status::None) {
      gWait = false;
      *st = s;
      return true;
    }
  }
  gWait = false;
  return false;
}

static int ceregStat(const char* buf) {
  const char* p = strstr(buf ? buf : "", "+CEREG:");
  if (!p) return -1;
  p += 7;
  int a = 0, b = 0;
  if (sscanf(p, " %d,%d", &a, &b) == 2) return b;
  if (sscanf(p, " %d", &a) == 1) return a;
  return -1;
}

static bool haveIp(const char* buf) {
  const char* p = strstr(buf ? buf : "", "+CGPADDR:");
  if (!p) return false;
  const char* c = strchr(p, ',');
  if (!c) return false;
  c++;
  while (*c == ' ' || *c == '"') c++;
  if (*c < '0' || *c > '9') return false;
  if (strncmp(c, "0.0.0.0", 7) == 0) return false;
  return true;
}

static bool qflstSize(const char* buf, uint32_t* sz) {
  const char* p = strstr(buf ? buf : "", "+QFLST:");
  if (!p) return false;
  const char* comma = strrchr(p, ',');
  if (!comma) return false;
  char* end = nullptr;
  unsigned long v = strtoul(comma + 1, &end, 10);
  if (end == comma + 1) return false;
  *sz = (uint32_t)v;
  return true;
}

static bool qfopenHandle(const char* buf, int* h) {
  const char* p = strstr(buf ? buf : "", "+QFOPEN:");
  if (!p) return false;
  char* end = nullptr;
  long v = strtol(p + 8, &end, 10);
  if (end == p + 8 || v < 0 || v > 65535) return false;
  *h = (int)v;
  return true;
}

// Beta.3 rolling fix. A modem that stayed powered after the last flash can still hold
// UFS:ota.bin open (AT+QFOPEN? -> +QFOPEN: "ota.bin",1,2). A later delete or write-open of
// it then fails ("update: err ufs open"). Before the image is deleted or opened we list the
// open files and AT+QFCLOSE every handle of the image file only. A failed list or close is
// ignored; the update continues. The modem is never reset or powered off for this.
static int gStaleH[4];
static int gStaleN = 0;
static int gStaleI = 0;

static bool staleList() {
  gStaleN = 0;
  gStaleI = 0;
  return issue("AT+QFOPEN?", 5000);
}

static void staleParse(BG77Modem::Status st, const char* file) {
  gStaleN = 0;
  gStaleI = 0;
  if (st != BG77Modem::Status::Ok) return;
  gStaleN = otaStaleOpenHandles(httpStageBuf(), file, gStaleH, 4);
}

// True when an AT+QFCLOSE was issued (gWait set). False when none are left or it did not start.
static bool staleCloseNext() {
  if (gStaleI >= gStaleN) return false;
  char c[24];
  snprintf(c, sizeof(c), "AT+QFCLOSE=%d", gStaleH[gStaleI++]);
  if (!issue(c, 5000)) {
    gStaleI = gStaleN;
    return false;
  }
  return true;
}

static bool parseManifest(const char* text, char* err, size_t errCap) {
  const char* why = nullptr;
  gVer[0] = 0;
  gBuild[0] = 0;
  gSize = 0;
  gHaveMan = false;
  gHaveSha = false;
  memset(&gMan, 0, sizeof(gMan));
  if (!text || !otaManifestParse(text, strlen(text), &gMan, &why)) {
    copyClip(err, errCap, why ? why : "manifest");
    return false;
  }
  if (strcmp(gMan.board, LTE_OTA_BOARD) != 0) {
    copyClip(err, errCap, "board");
    return false;
  }
  copyClip(gVer, sizeof(gVer), gMan.version);
  copyClip(gBuild, sizeof(gBuild), gMan.build);
  gSize = gMan.size;
  memcpy(gExpect, gMan.sha256, 32);
  memcpy(gShaHex, gMan.sha_hex, 65);
  gPages = (gSize + kOtaPage - 1u) / kOtaPage;
  gHaveMan = true;
  gHaveSha = true;
  return true;
}

static void ensureBuiltIn() {
  if (gBuiltInReady) return;
  if (!otaHexToBytes(kBuiltInPubHex, gBuiltInPub, 32)) memset(gBuiltInPub, 0, sizeof(gBuiltInPub));
  gBuiltInReady = true;
}

static const uint8_t* activePub() {
  ensureBuiltIn();
  return gOverride ? gPub : gBuiltInPub;
}

static const char* manifestUrl() {
  if (gUrl[0]) return gUrl;
  return gStable ? kStableUrl : kBetaUrl;
}

// ed25519_verify uses a few KB of stack. Call only from the main loop.
static bool sigOkNow() {
  if (!gMan.have_sig) return false;
  feedWdt();
  yield();
  bool ok = otaManifestVerify(&gMan, activePub());
  feedWdt();
  yield();
  return ok;
}

// Store next_pub only when a verified image is about to be flashed.
// A failed flash leaves the override; `set lte.ota.pubkey default` restores
// the built-in key. next_pub equal to the built-in key clears an override.
static void applyNextPub() {
  if (gJob == Job::Local || !gHaveMan || !gMan.have_next_pub) return;
  uint8_t key[32];
  if (!otaHexToBytes(gMan.next_pub, key, 32)) return;
  ensureBuiltIn();
  bool toDefault = memcmp(key, gBuiltInPub, 32) == 0;
  if (toDefault) {
    if (!gOverride) return;
    gOverride = false;
    memset(gPub, 0, sizeof(gPub));
  } else if (gOverride && memcmp(key, gPub, 32) == 0) {
    return;
  } else {
    memcpy(gPub, key, 32);
    gOverride = true;
  }
  if (!lteBridgeSaveCfg()) Serial.println("lte ota: next_pub not saved");
  else Serial.println("lte ota: next_pub stored");
}

// lte.ota.minv is still stored. It does not block a download or a flash.
static bool battHard(char* why, size_t cap) {
  (void)why;
  (void)cap;
  return true;
}

static void beginVerify() {
  shaInit(&gSha);
  gCrc16 = 0xFFFF;
  gOff = 0;
  gPage = 0;
  gTry = 0;
  gHaveVec = false;
  gHandle = -1;
  gLastTenth = -1;
  gPh = Ph::Ver;
  gStep = 0;
  gWait = false;
  setWord("verifying 0%");
}

static void noteProgress() {
  uint32_t pct = gPages ? (gPage * 100u / gPages) : 0;
  snprintf(gPhaseWord, sizeof(gPhaseWord), "verifying %lu%%", (unsigned long)pct);
  int tenth = (int)(pct / 10u);
  if (tenth != gLastTenth) {
    gLastTenth = tenth;
    Serial.print("lte ota: verifying ");
    Serial.print((unsigned long)pct);
    Serial.println("%");
  }
}

static void pumpPower() {
  BG77Modem& m = lteBridgeModem();
  if (m.isReady()) {
    gPh = Ph::At;
    gStep = 0;
    gWait = false;
    gAtTries = 0;
    gWaitUntil = 0;
    return;
  }
  if (m.isOff() && !gPw) {
    Serial.println("lte ota: power on");
    if (!m.startPowerOn()) {
      fail("power on");
      return;
    }
    gPw = true;
    gPwT0 = millis();
  }
  if (gPw && (uint32_t)(millis() - gPwT0) > 40000UL) fail("no modem");
}

static void afterAt() {
  gStep = 0;
  gWait = false;
  gWaitUntil = 0;
  if ((gJob == Job::Check || gJob == Job::Start) && gPendingDelete) {
    gPh = Ph::Del;
    return;
  }
  if (gJob == Job::Check || gJob == Job::Start) {
    gPh = Ph::Net;
    gCpinArmed = 0;
    gNetAux = 0;
    gQini = -1;
  }
  else if (gJob == Job::Local) gPh = Ph::Local;
  else if (gJob == Job::Clear || gJob == Job::Ls || gJob == Job::Rm) gPh = Ph::Local;
  else fail("job");
}

static void pumpAt() {
  BG77Modem::Status st;
  if (gWaitUntil && !gWait && (int32_t)(millis() - gWaitUntil) < 0) return;
  gWaitUntil = 0;
  if (gWait) {
    if (!take(&st)) return;
    if (gStep == 0) {
      if (st != BG77Modem::Status::Ok) {
        if (++gAtTries < 12) {
          gWaitUntil = millis() + 500;
          return;
        }
        fail("no AT");
        return;
      }
      gStep = 1;
      return;
    }
    afterAt();
    return;
  }
  if (gStep == 0) {
    if (!issue("AT", 2000)) fail("no AT");
  } else if (!issue("ATE0", 3000)) {
    fail("no AT");
  }
}

static void pumpDel() {
  BG77Modem::Status st;
  if (gWait) {
    if (!take(&st)) return;
    if (gStep == 0) {  // AT+QFOPEN? answered (or failed: nothing to close)
      staleParse(st, "ota.bin");
      gStep = 1;
      return;
    }
    if (gStep == 1) return;  // one AT+QFCLOSE done; the next pass closes the next or deletes
    gPendingDelete = false;
    gPh = Ph::Net;
    gStep = 0;
    gCpinArmed = 0;
    gNetAux = 0;
    gQini = -1;
    return;
  }
  // Beta.3 rolling fix: close a handle the modem still holds on the image before deleting it.
  if (gStep == 0) {
    if (!staleList()) gStep = 1;
    return;
  }
  if (gStep == 1) {
    if (staleCloseNext()) return;
    gStep = 2;
  }
  // Left from the previous successful flash. Not deleted on `lte update local`.
  if (!issue("AT+QFDEL=\"UFS:ota.bin\"", 8000)) fail("qfdel");
}

static uint8_t gNetQcfg = 0;  // steps 2/3: 0 query, 1 write
static uint8_t gNetPsm = 0;   // steps 4/6 (CPSMS, CEDRXS): 0 read, 1 write only when not already off

static bool issueNet() {
  const uint32_t t = 8000;
  const char* apn = lteBridgeApn();
  if (!apn) apn = "";
  switch (gStep) {
    case 0:
      gNetQcfg = 0;
      gNetPsm = 0;
      if (gCtxReuse) {
        // A check-in just ended well. Look at its context before any bring-up command touches it.
        gStep = 20;
        return issue("AT+CEREG?", 5000);
      }
      return issue("AT+CFUN=1", 15000);
    case 1: return issue("AT+CPIN?", 5000);
    // Read first; write (effect 1 = network search now) only when the saved value differs.
    case 2: return issue(gNetQcfg ? "AT+QCFG=\"nwscanseq\",0203,1" : "AT+QCFG=\"nwscanseq\"", t);
    case 3: return issue(gNetQcfg ? "AT+QCFG=\"iotopmode\",0,1" : "AT+QCFG=\"iotopmode\"", t);
    case 4: return issue(gNetPsm ? "AT+CPSMS=0" : "AT+CPSMS?", t);
    case 5: return issue("AT+CEREG?", 5000);
    case 6: return issue(gNetPsm ? "AT+CEDRXS=0" : "AT+CEDRXS?", 5000);
    case 7: return issue("AT+CSQ", 5000);
    case 8: return issue("AT+QCSQ", 5000);
    case 9: return issue("AT+COPS?", 8000);
    case 10: return issue("AT+CGMR", 5000);
    case 11:
      snprintf(gCmd, sizeof(gCmd), "AT+QICSGP=1,1,\"%s\",\"\",\"\",0", apn);
      return issue(gCmd, 8000);
    case 12: return issue("AT+QIACT=1", 60000);
    case 13: return issue("AT+CGPADDR=1", 8000);
    case 21: return issue("AT+QIACT?", 8000);
    default: return issue("AT", 2000);
  }
}

static bool otaGateStop(SimGateAct act) {
  if (act == SIM_GATE_READY) return false;
  if (act == SIM_GATE_PIN) fail("sim pin");
  else if (act == SIM_GATE_PUK) fail("sim puk");
  else if (act == SIM_GATE_MISSING) fail("sim missing");
  else fail("sim not ready");
  return true;
}

static void enterMan();

static void pumpNet() {
  BG77Modem::Status st;
  if (gWaitUntil && !gWait && (int32_t)(millis() - gWaitUntil) < 0) return;
  if (!gWait) gWaitUntil = 0;
  if (gWait) {
    if (!take(&st)) return;
    if (gStep == 20) {
      int reg = (st == BG77Modem::Status::Ok) ? ceregStat(httpStageBuf()) : -1;
      if (lteRegOk(reg)) {
        gStep = 21;
        return;
      }
      gCtxReuse = false;  // not registered: the normal bring-up below
      gStep = 0;
      return;
    }
    if (gStep == 21) {
      gCtxReuse = false;
      if (st == BG77Modem::Status::Ok && lteCtxActiveText(httpStageBuf())) {
        Serial.println("lte ota: using the check-in data context");
        gOtaTlsTry = 0;
        enterMan();
        return;
      }
      gStep = 0;  // no active context: the normal bring-up below
      return;
    }
    if (gStep == 1 && gNetAux == 1) {
      int q = -1;
      if (simParseQinistat(httpStageBuf(), &q)) gQini = q;
      gNetAux = 0;
      uint32_t elapsed = gCpinArmed ? (uint32_t)(millis() - gCpinT0) : 0;
      SimGateAct act = simGateAct(&gOtaCpin, gQini, elapsed);
      if (act == SIM_GATE_WAIT) {
        gWaitUntil = millis() + SIM_CPIN_GAP_MS;
        return;
      }
      if (otaGateStop(act)) return;
      gStep = 2;
      return;
    }
    if (gStep == 1) {
      if (!gCpinArmed) {
        gCpinT0 = millis();
        gCpinArmed = 1;
      }
      gOtaCpin = simParseCpin(httpStageBuf());
      uint32_t elapsed = (uint32_t)(millis() - gCpinT0);
      SimGateAct act = simGateAct(&gOtaCpin, -1, elapsed);
      if (act == SIM_GATE_WAIT) {
        gNetAux = 1;
        if (!issue("AT+QINISTAT", 3000)) fail("bringup");
        return;
      }
      if (otaGateStop(act)) return;
    } else if ((gStep == 2 || gStep == 3) && gNetQcfg == 0) {
      bool same = (st == BG77Modem::Status::Ok) &&
                  lteQcfgIs(httpStageBuf(), gStep == 2 ? "nwscanseq" : "iotopmode", gStep == 2 ? "0203" : "0");
      if (!same) {
        gNetQcfg = 1;  // write it this once
        return;
      }
    } else if ((gStep == 4 || gStep == 6) && gNetPsm == 0) {
      bool off = (st == BG77Modem::Status::Ok) &&
                 (gStep == 4 ? ltePsmOffText(httpStageBuf()) : lteEdrxOffText(httpStageBuf()));
      if (!off) {
        gNetPsm = 1;  // write it this once
        return;
      }
    } else if (gStep == 5) {
      int reg = (st == BG77Modem::Status::Ok) ? ceregStat(httpStageBuf()) : -1;
      if (reg == 1 || reg == 5) {
        gStep = 6;
        return;
      }
      // CEREG 3 can be a transient visited-PLMN reject while the modem hunts.
      // Keep polling; the OTA job deadline still ends a real failure.
      if (reg == 3) gRegDeniedSeen = true;
      gWaitUntil = millis() + 2000;
      return;
    } else if (gStep == 11 && st != BG77Modem::Status::Ok) {
      fail("qicsgp");
      return;
    } else if (gStep == 13) {
      if (st != BG77Modem::Status::Ok || !haveIp(httpStageBuf())) {
        fail("no ip");
        return;
      }
      // TLS runs on the nRF52 (TlsSock.cpp). The modem's QSSLCFG / QHTTPCFG setup is not needed.
      gOtaTlsTry = 0;
      enterMan();
      return;
    } else if (st != BG77Modem::Status::Ok) {
      bool optional = (gStep == 2 || gStep == 3 || gStep == 4 || gStep == 6 || gStep == 7 || gStep == 8 ||
                       gStep == 9 || gStep == 10 || gStep == 12);
      if (gStep == 0 && st != BG77Modem::Status::Ok) {
        fail("cfun");
        return;
      }
      if (!optional && gStep != 0) {
        fail("bringup");
        return;
      }
    }
    if (gStep == 2 || gStep == 3) gNetQcfg = 0;  // next setting starts with its read
    if (gStep == 4 || gStep == 6) gNetPsm = 0;
    gStep++;
    return;
  }
  if (gStep == 1 && !gCpinArmed) {
    gCpinT0 = millis();
    gCpinArmed = 1;
  }
  if (!issueNet()) fail("bringup");
}

static void enterMan() {
  gPh = Ph::Man;
  gStep = 0;
  gHops = 0;
  gWait = false;
  // Multi-delta-aware firmware asks for rak-lte.v2.manifest next to the legacy manifest.
  // Legacy units keep fetching rak-lte.manifest, which stays under 1025 bytes.
  char v2[256];
  if (gV2State == 0 && otaManifestV2Url(urlBuf(), v2, sizeof(v2))) {
    copyClip(gManReqUrl, sizeof(gManReqUrl), urlBuf());
    copyClip(urlBuf(), urlCap(), v2);
    gV2State = 1;
  } else if (gV2State == 0) {
    copyClip(gManReqUrl, sizeof(gManReqUrl), urlBuf());
  }
}

// v2 manifest missing or unusable: fetch the legacy manifest instead.
static bool v2FallbackToLegacy(const char* why) {
  if (gV2State != 1) return false;
  Serial.print("lte ota: v2 manifest unavailable (");
  Serial.print(why ? why : "err");
  Serial.println("), using rak-lte.manifest");
  gV2State = 3;
  copyClip(urlBuf(), urlCap(), gManReqUrl);
  gHops = 0;
  gOtaTlsTry = 0;
  gStep = 0;
  gWait = false;
  return true;
}

static void beginHash() {
  shaInit(&gRun);
  gOff = 0;
  gPh = Ph::Hash;
  gStep = 0;
  gWait = false;
  setWord("checking");
}

static void finishHash() {
  uint8_t dig[32];
  shaFinal(&gRun, dig);
  bool same = memcmp(dig, gExpect, 32) == 0;
  // sha256 of the running image (compared above) decides current vs available.
  // The manifest build id is only a label: a firmware built before its commit
  // is made embeds the parent sha, so the id can match and the image still differ.
  const char* b = gBuild[0] ? gBuild : "-";
  if (same) {
    snprintf(gResult, sizeof(gResult), "update: current %s (%s)", gVer, b);
    succeed();
    return;
  }
  snprintf(gResult, sizeof(gResult), "update: available %s %s %lu", gVer, b, (unsigned long)gSize);
  lteBridgeLastBegin("update", gResult);
  Serial.print("lte ota: ");
  Serial.println(gResult);
  if (gJob == Job::Check) {
    succeed();
    return;
  }
  char why[48];
  if (!battHard(why, sizeof(why))) {
    fail(why);
    return;
  }
  OtaGate gate;
  if (!otaGate(gSize, nullptr, &gate)) {
    fail(gate.err);
    return;
  }
  if (!gDeltaTried && (gMan.have_delta || gMan.extra_count > 0)) {
    buildCandidates();
    if (gMan.extra_count == 0) {
      // Legacy single-delta manifest: unchanged order (signature first, then base hash).
      bool dsigOk = candSigOk(0);
      if (dsigOk) {
        startCandidateHash();
        return;
      }
      Serial.println("lte ota: delta sig invalid, using full image");
      otaWayCleanReason("delta sig", gDeltaWhy, sizeof(gDeltaWhy));
      gDeltaTried = true;
    } else {
      // Multi-delta: hash the running image against each candidate base in turn.
      startCandidateHash();
      return;
    }
  }
  gDeltaMode = false;
  copyClip(gFile, sizeof(gFile), "ota.bin");
  copyClip(urlBuf(), urlCap(), gMan.url);
  gHops = 0;
  gOtaTlsTry = 0;
  gPh = Ph::Dl;
  gStep = 0;
  gWait = false;
  setWord("downloading");
  Serial.print("lte ota: full download ");
  Serial.print((unsigned long)gSize);
  Serial.println(" B");
}


// ---- Multi-delta candidate selection ----
// Slot 0 is the legacy delta_* block (when present); slots 1.. are extra d2.. entries.

static void buildCandidates() {
  gCandN = 0;
  gCand = 0;
  gCandSigBad = false;
  if (gMan.have_delta) gCandN = 1;
  for (int i = 0; i < OTA_DELTA_MAX - 1; i++) {
    if (gMan.extra[i].present) {
      if (gCandN == 0 && !gMan.have_delta) {
        // extras without a legacy block: keep slot numbering simple by counting from 1
      }
      gCandN++;
    }
  }
}

// Maps candidate ordinal k (0..gCandN-1) to a slot.
static int candSlot(uint8_t k) {
  uint8_t seen = 0;
  if (gMan.have_delta) {
    if (k == 0) return 0;
    seen = 1;
  }
  for (int i = 0; i < OTA_DELTA_MAX - 1; i++) {
    if (!gMan.extra[i].present) continue;
    if (seen == k) return i + 1;
    seen++;
  }
  return -1;
}

static uint32_t candFromSize(int slot) {
  return slot == 0 ? gMan.delta_from_size : gMan.extra[slot - 1].from_size;
}

static const uint8_t* candFromSha(int slot) {
  return slot == 0 ? gMan.delta_from_sha256 : gMan.extra[slot - 1].from_sha256;
}

static bool candSigOk(int slot) {
  feedWdt();
  yield();
  bool ok = slot == 0 ? (gMan.have_delta_sig && otaManifestDeltaVerify(&gMan, activePub()))
                      : otaManifestExtraDeltaVerify(&gMan, &gMan.extra[slot - 1], activePub());
  feedWdt();
  yield();
  return ok;
}

// Copies the chosen extra entry into the legacy delta fields so download, verify and
// apply use one path. Returns false if its locator cannot be resolved.
static bool candSelect(int slot) {
  if (slot == 0) return true;
  const OtaDeltaEntry* e = &gMan.extra[slot - 1];
  char url[256];
  if (!otaDeltaResolveLoc(gManReqUrl, e, url, sizeof(url))) return false;
  gMan.delta_from_size = e->from_size;
  memcpy(gMan.delta_from_sha256, e->from_sha256, 32);
  memcpy(gMan.delta_from_sha_hex, e->from_sha_hex, 65);
  gMan.delta_size = e->size;
  memcpy(gMan.delta_sha256, e->sha256, 32);
  memcpy(gMan.delta_sha_hex, e->sha_hex, 65);
  copyClip(gMan.delta_url, sizeof(gMan.delta_url), url);
  gMan.have_delta = true;
  return true;
}

static void startCandidateHash() {
  shaInit(&gRun);
  gOff = 0;
  gPh = Ph::DeltaHash;
  gStep = 0;
  gWait = false;
  setWord("checking delta");
}

static void startFullDownload() {
  gDeltaMode = false;
  gDeltaTried = true;
  copyClip(gFile, sizeof(gFile), "ota.bin");
  copyClip(urlBuf(), urlCap(), gMan.url);
  gHops = 0;
  gOtaTlsTry = 0;
  gPh = Ph::Dl;
  gStep = 0;
  gWait = false;
  setWord("downloading");
  Serial.print("lte ota: full download ");
  Serial.print((unsigned long)gSize);
  Serial.println(" B");
}

static void syncCloseHandle(int* h) {
  if (!h || *h < 0) return;
  snprintf(gCmd, sizeof(gCmd), "AT+QFCLOSE=%d", *h);
  if (issue(gCmd, 5000)) {
    BG77Modem::Status st;
    spinStatus(5000, &st);
  }
  *h = -1;
}

static void syncDelFile(const char* name) {
  if (!name || !name[0]) return;
  snprintf(gCmd, sizeof(gCmd), "AT+QFDEL=\"UFS:%s\"", name);
  if (issue(gCmd, 5000)) {
    BG77Modem::Status st;
    spinStatus(5000, &st);
  }
}

static void fallbackToFull(const char* why) {
  otaWayCleanReason(why, gDeltaWhy, sizeof(gDeltaWhy));
  Serial.print("lte ota: delta fallback (");
  Serial.print(why ? why : "err");
  Serial.println(") -> full image");
  syncCloseHandle(&gPatHandle);
  syncCloseHandle(&gHandle);
  syncDelFile(kDeltaFile);
  gDelPat = false;
  startFullDownload();
}

static void deltaNoMatch() {
  if (gCandSigBad) {
    Serial.println("lte ota: delta sig invalid, using full image");
    otaWayCleanReason("delta sig", gDeltaWhy, sizeof(gDeltaWhy));
  } else {
    Serial.println("lte ota: delta base mismatch, using full image");
    otaWayCleanReason("base mismatch", gDeltaWhy, sizeof(gDeltaWhy));
  }
  gDeltaTried = true;
  startFullDownload();
}

static void nextCandidateOrFull() {
  gCand++;
  if (gCand < gCandN) {
    startCandidateHash();
    return;
  }
  deltaNoMatch();
}

static void pumpDeltaHash() {
  int slot = candSlot(gCand);
  if (slot < 0) {
    deltaNoMatch();
    return;
  }
  uint32_t fromSize = candFromSize(slot);
  if (gOff >= fromSize) {
    uint8_t dig[32];
    shaFinal(&gRun, dig);
    if (memcmp(dig, candFromSha(slot), 32) == 0) {
      if (!candSigOk(slot)) {
        Serial.println("lte ota: delta sig invalid for matching base");
        gCandSigBad = true;
        nextCandidateOrFull();
        return;
      }
      if (!candSelect(slot)) {
        Serial.println("lte ota: delta url invalid");
        nextCandidateOrFull();
        return;
      }
      gDeltaMode = true;
      gDeltaTried = true;
      gDelPat = true;
      copyClip(gFile, sizeof(gFile), kDeltaFile);
      copyClip(urlBuf(), urlCap(), gMan.delta_url);
      gHops = 0;
      gOtaTlsTry = 0;
      gPh = Ph::Dl;
      gStep = 0;
      gWait = false;
      setWord("downloading delta");
      gDeltaPatch = gMan.delta_size;
      Serial.print("lte ota: delta match (");
      Serial.print((unsigned long)gMan.delta_size);
      Serial.print(" B vs ");
      Serial.print((unsigned long)gSize);
      Serial.println(" B full)");
      return;
    }
    if (gMan.extra_count > 0) {
      nextCandidateOrFull();
      return;
    }
    Serial.println("lte ota: delta base mismatch, using full image");
    otaWayCleanReason("base mismatch", gDeltaWhy, sizeof(gDeltaWhy));
    startFullDownload();
    return;
  }
  uint32_t n = fromSize - gOff;
  if (n > 4096u) n = 4096u;
  const uint8_t* p = (const uint8_t*)(kOtaAppBase + gOff);
  shaUpdate(&gRun, p, n);
  gOff += n;
}

static void pumpHash() {
  if (gOff >= gSize) {
    finishHash();
    return;
  }
  uint32_t n = gSize - gOff;
  if (n > 4096u) n = 4096u;
  const uint8_t* p = (const uint8_t*)(kOtaAppBase + gOff);
  shaUpdate(&gRun, p, n);
  gOff += n;
}

// True when the caller should issue the URL again. False when fail() already ran.
static bool followRedirect(int code) {
  // Shared with check-in. The two jobs never run together. resolve() uses
  // httpStageBuf as scratch after this snapshot has already been parsed.
  HttpParsed* hp = httpParsedScratch();
  HttpDecision* dec = httpDecisionScratch();
  const char* body = (const char*)lteBridgeCap();
  if (!body) body = "";
  httpParseResponse(body, strlen(body), hp);
  int status = hp->saw_status ? hp->status : code;
  httpDecideRedirect(status, hp->location, hp->has_location, urlBuf(), gHops, dec);
  if (dec->act == HTTP_ACT_FOLLOW) {
    copyClip(urlBuf(), urlCap(), dec->next);
    gHops++;
    return true;
  }
  if (gPh == Ph::Dl && gDeltaMode) {
    fallbackToFull(dec->err ? dec->err : "redirect");
    return false;
  }
  fail(dec->err ? dec->err : "redirect");
  return false;
}

static bool isRedirect(int code) {
  return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

// ---- Manifest and image download over the TLS-socket route (TlsSock.cpp). ----
// The modem's own resolver and QHTTP are not used: the nRF52 resolves the host with a live UDP query
// to the network DNS servers, opens a modem TCP socket to that address, and runs TLS 1.2 itself with
// the URL host as SNI and the public roots checked. The signature checks below are unchanged.
static TlsSockJob gOtaTls;
static bool gOtaTlsRun = false;
static char gOtaReq[1400];
static char gOtaPath[1100];

static bool otaTlsStart(const char* url, const char* ufs, uint32_t limitMs) {
  char host[96];
  if (!url || !httpSplitHttps(url, host, sizeof(host), gOtaPath, sizeof(gOtaPath))) {
    fail("url");
    return false;
  }
  int n = snprintf(gOtaReq, sizeof(gOtaReq),
                   "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: MeshCore-RAK-LTE/" FORK_VERSION
                   "\r\nAccept: */*\r\nConnection: close\r\n\r\n",
                   gOtaPath, host);
  if (n <= 0 || n >= (int)sizeof(gOtaReq)) {
    fail("Err - redirect url too long");
    return false;
  }
  memset(&gOtaTls, 0, sizeof(gOtaTls));
  copyClip(gOtaTls.host, sizeof(gOtaTls.host), host);
  gOtaTls.req = gOtaReq;
  gOtaTls.reqLen = (uint16_t)n;
  gOtaTls.epoch = lteBridgeClockNow();
  gOtaTls.resp = (char*)lteBridgeCap();
  gOtaTls.respCap = (uint16_t)lteBridgeCapCap();
  gOtaTls.ufsFile = ufs;
  gOtaTls.allowRebuild = true;
  uint32_t left = kSessionMs - (uint32_t)(millis() - gT0);
  if (left > 10000UL) left -= 5000UL;
  gOtaTls.limitMs = limitMs < left ? limitMs : left;
  Serial.print("lte ota tls: GET ");
  Serial.println(host);
  if (!tlsSockStart(&lteBridgeModem(), &gOtaTls)) {
    fail("tls start");
    return false;
  }
  gOtaTlsRun = true;
  return true;
}

static void otaTlsNote() {
  const TlsSockJob& j = gOtaTls;
  char ip1[8];
  ip1[0] = 0;
  const char* d = strchr(j.ip, '.');
  if (d) {
    size_t n = (size_t)(d - j.ip);
    if (n > 3) n = 3;
    memcpy(ip1, j.ip, n);
    ip1[n] = 0;
  }
  Serial.print("lte ota tls: http ");
  Serial.print(j.status);
  Serial.print(" body ");
  Serial.print((unsigned long)j.bodyLen);
  Serial.print(" dns ");
  Serial.print(j.dns[0] ? j.dns : "-");
  Serial.print(" ip ");
  Serial.print(ip1[0] ? ip1 : "-");
  Serial.print(".x.x.x tls ");
  Serial.print((unsigned long)j.tlsMs);
  Serial.print(" ms total ");
  Serial.print((unsigned long)j.totalMs);
  Serial.print(" ms");
  if (j.rebuilt) Serial.print(" rebuilt");
  if (j.why[0]) {
    Serial.print(" | ");
    Serial.print(j.why);
  }
  Serial.println();
}

// True once the job has finished and the modem is ours again.
static bool otaTlsFinished() {
  if (!gOtaTlsRun) return false;
  if (!gOtaTls.done || tlsSockActive()) return false;
  gOtaTlsRun = false;
  otaTlsNote();
  return true;
}

static void manifestText(char* man) {
  if (!httpPayloadBody(man, strlen(man), man, OTA_MANIFEST_MAX_BYTES + 1)) {
    if (v2FallbackToLegacy("manifest body")) return;
    fail("manifest");
    return;
  }
  char why[32];
  if (!parseManifest(man, why, sizeof(why))) {
    if (v2FallbackToLegacy(why)) return;
    fail(why);
    return;
  }
  if (!sigOkNow()) {
    if (v2FallbackToLegacy("sig")) return;
    fail("sig");
    return;
  }
  if (gV2State == 1) gV2State = 2;
  OtaGate gate;
  if (!otaGate(gSize, nullptr, &gate)) {
    fail(gate.err);
    return;
  }
  OtaSeqKind sk = otaSeqClassify(gMan.have_seq, gMan.seq, (uint32_t)FW_OTA_SEQ);
  bool automatic = (gPol == Pol::Auto);
  bool force = (gPol == Pol::Force);
  if (sk == OTA_SEQ_SAME) {
    const char* b = gBuild[0] ? gBuild : "-";
    snprintf(gResult, sizeof(gResult), "update: current %s (%s)", gVer, b);
    succeed();
    return;
  }
  if (!otaSeqAllowsApply(sk, force, automatic)) {
    fail(sk == OTA_SEQ_ABSENT ? "no seq" : "downgrade");
    return;
  }
  lteBridgeLastAdd(gVer);
  beginHash();
}

static void pumpMan() {
  if (gStep == 10) {
    if (!otaTlsFinished()) return;
    const TlsSockJob& j = gOtaTls;
    if (j.status <= 0) {
      if (gOtaTlsTry < 1) {
        gOtaTlsTry++;
        gStep = 0;
        gWaitUntil = millis() + 3000UL;
        return;
      }
      if (v2FallbackToLegacy(j.why[0] ? j.why : "manifest tls")) return;
      fail(j.why[0] ? j.why : "manifest tls");
      return;
    }
    const char* resp = j.resp;
    if (isRedirect(j.status)) {
      if (!followRedirect(j.status)) return;
      gStep = 0;
      return;
    }
    if (j.status != 200) {
      if (v2FallbackToLegacy("manifest http")) return;
      fail("manifest http");
      return;
    }
    int b = tsHttpBodyOffset(resp, j.respLen);
    if (b < 0) {
      if (v2FallbackToLegacy("manifest")) return;
      fail("manifest");
      return;
    }
    // Manifest text goes in the shared Location buffer (free during parse).
    // Cap is OTA_MANIFEST_MAX_BYTES (2048); the buffer holds HTTP_URL_MAX + 1 = 2049.
    char* man = httpParsedScratch()->location;
    size_t bl = j.respLen - (size_t)b;
    if (bl > OTA_MANIFEST_MAX_BYTES || bl >= (size_t)HTTP_URL_MAX + 1) {
      if (v2FallbackToLegacy("manifest size")) return;
      fail("manifest");
      return;
    }
    memcpy(man, resp + b, bl);
    man[bl] = 0;
    manifestText(man);
    return;
  }
  if (gWaitUntil && (int32_t)(millis() - gWaitUntil) < 0) return;
  gWaitUntil = 0;
  if (gStep == 0) {
    if (!otaTlsStart(urlBuf(), nullptr, 120000UL)) return;
    gStep = 10;
  }
}

static void pumpDl() {
  BG77Modem::Status st;
  if (gStep == 10) {
    if (!otaTlsFinished()) return;
    const TlsSockJob& j = gOtaTls;
    if (j.status <= 0) {
      if (gOtaTlsTry < 1) {
        gOtaTlsTry++;
        gStep = 0;  // beta.3 rolling fix: the retry closes a leftover handle and deletes again
        gWaitUntil = millis() + 3000UL;
        return;
      }
      if (gDeltaMode) {
        fallbackToFull(j.why[0] ? j.why : "delta tls");
        return;
      }
      gDelBin = true;
      fail(j.why[0] ? j.why : "image tls");
      return;
    }
    if (isRedirect(j.status)) {
      if (!followRedirect(j.status)) return;
      gStep = 1;
      return;
    }
    if (j.status != 200) {
      if (gDeltaMode) {
        fallbackToFull("delta http");
        return;
      }
      fail("image http");
      return;
    }
    snprintf(gCmd, sizeof(gCmd), "AT+QFLST=\"UFS:%s\"", gFile);
    gStep = 6;
    if (!issue(gCmd, 8000)) fail("qflst");
    return;
  }
  if (gWaitUntil && !gWait && (int32_t)(millis() - gWaitUntil) < 0) return;
  if (!gWait) gWaitUntil = 0;
  if (gWait) {
    if (!take(&st)) return;
    if (gStep == 0) {  // AT+QFOPEN? answered (or failed: nothing to close)
      staleParse(st, gFile);
      gStep = 2;
      return;
    }
    if (gStep == 2) return;  // one AT+QFCLOSE done; the next pass closes the next or deletes
    if (gStep == 4) {        // delete answered (result ignored, as before)
      gStep = 1;
      return;
    }
    if (gStep == 6) {
      uint32_t sz = 0;
      uint32_t wantSz = gDeltaMode ? gMan.delta_size : gSize;
      if (st != BG77Modem::Status::Ok || !qflstSize(httpStageBuf(), &sz) || sz != wantSz) {
        if (gDeltaMode) {
          fallbackToFull("delta size");
          return;
        }
        gDelBin = true;
        copyClip(gFailWhy, sizeof(gFailWhy), "size mismatch");
        gPh = Ph::Clean;
        gStep = 0;
        gWait = false;
        return;
      }
      if (gDeltaMode) {
        gPh = Ph::DeltaApply;
        gStep = 0;
        gWait = false;
        gPatHandle = -1;
        gHandle = -1;
        gPatOff = 0;
        gLastTenth = -1;
        shaInit(&gSha);
        setWord("patching 0%");
        return;
      }
      beginVerify();
      return;
    }
    return;
  }
  // Beta.3 rolling fix: close leftover handles of the image file, then delete it. Every
  // image download starts here, retries included.
  if (gStep == 0) {
    if (!staleList()) gStep = 2;
    return;
  }
  if (gStep == 2) {
    if (staleCloseNext()) return;
    gStep = 4;
    snprintf(gCmd, sizeof(gCmd), "AT+QFDEL=\"UFS:%s\"", gFile);
    if (!issue(gCmd, 8000)) fail("qfdel");
    return;
  }
  if (gStep == 1) {
    // Image: the modem writes the 200 body straight into UFS:<file>. 20 min covers ~580 KB on LTE-M.
    if (!otaTlsStart(urlBuf(), gFile, 1200000UL)) return;
    gStep = 10;
  }
}


static bool deltaOutWrite(void* ctx, const uint8_t* data, size_t len) {
  (void)ctx;
  if (gHandle < 0) return false;
  BG77Modem& m = lteBridgeModem();
  while (len > 0) {
    size_t k = len > 1024u ? 1024u : len;
    snprintf(gCmd, sizeof(gCmd), "AT+QFWRITE=%d,%u,10", gHandle, (unsigned)k);
    if (!issue(gCmd, 10000)) return false;
    BG77Modem::Status st;
    if (!spinStatus(10000, &st) || st != BG77Modem::Status::Connect) return false;
    if (!m.startRaw(data, k, 15000, nullptr)) return false;
    gWait = true;
    if (!spinStatus(15000, &st) || st != BG77Modem::Status::Ok) return false;
    if (!strstr(httpStageBuf(), "+QFWRITE:")) return false;
    data += k;
    len -= k;
  }
  return true;
}

static void notePatchProgress() {
  uint32_t pct = gSize ? (gDelta.out_pos * 100u / gSize) : 0;
  if (pct > 100u) pct = 100u;
  snprintf(gPhaseWord, sizeof(gPhaseWord), "patching %lu%%", (unsigned long)pct);
  int tenth = (int)(pct / 10u);
  if (tenth != gLastTenth) {
    gLastTenth = tenth;
    Serial.print("lte ota: patching ");
    Serial.print((unsigned long)pct);
    Serial.println("%");
  }
}

static void pumpDeltaApply() {
  BG77Modem::Status st;
  if (gWait) {
    if (!take(&st)) return;
    if (gStep == 0) {  // QFOPEN ota.pat
      if (st != BG77Modem::Status::Ok || !qfopenHandle(httpStageBuf(), &gPatHandle)) {
        fallbackToFull("pat open");
        return;
      }
      gPatOff = 0;
      gStep = 1;
      return;
    }
    if (gStep == 2) {  // QFSEEK ota.pat -> 0
      if (st != BG77Modem::Status::Ok) {
        fallbackToFull("pat seek");
        return;
      }
      gStep = 3;
      return;
    }
    if (gStep == 3) {  // staleList for ota.bin
      staleParse(st, "ota.bin");
      gStep = 4;
      return;
    }
    if (gStep == 4) return;  // staleCloseNext
    if (gStep == 5) {        // QFDEL ota.bin
      gStep = 6;
      return;
    }
    if (gStep == 6) {  // QFOPEN ota.bin for write
      if (st != BG77Modem::Status::Ok || !qfopenHandle(httpStageBuf(), &gHandle)) {
        fallbackToFull("bin open");
        return;
      }
      otaDeltaInit(&gDelta, (const uint8_t*)kOtaAppBase, gMan.delta_from_size, gSize, deltaOutWrite, nullptr);
      gPatOff = 0;
      gLastTenth = -1;
      gStep = 7;
      return;
    }
    return;
  }

  // Step 0: open UFS:ota.pat read-only
  if (gStep == 0) {
    snprintf(gCmd, sizeof(gCmd), "AT+QFOPEN=\"UFS:%s\",2", kDeltaFile);
    if (!issue(gCmd, 8000)) fallbackToFull("pat open");
    return;
  }

  // Step 1: verify delta_sha256 of UFS:ota.pat in 1 KB ticks
  if (gStep == 1) {
    if (gPatOff >= gMan.delta_size) {
      uint8_t dig[32];
      shaFinal(&gSha, dig);
      if (memcmp(dig, gMan.delta_sha256, 32) != 0) {
        fallbackToFull("delta sha");
        return;
      }
      snprintf(gCmd, sizeof(gCmd), "AT+QFSEEK=%d,0,0", gPatHandle);
      gStep = 2;
      if (!issue(gCmd, 8000)) fallbackToFull("pat seek");
      return;
    }
    uint32_t want = gMan.delta_size - gPatOff;
    if (want > 1024u) want = 1024u;
    snprintf(gCmd, sizeof(gCmd), "AT+QFREAD=%d,%lu", gPatHandle, (unsigned long)want);
    bool ok = false;
    if (lteBridgeModem().startCapture(gCmd, otaPageBuf(), 1024, 8000)) {
      gWait = true;
      BG77Modem::Status cst;
      ok = spinStatus(8000, &cst) && cst == BG77Modem::Status::Ok;
    }
    uint16_t n = lteBridgeModem().captureLen();
    if (!ok || n != want) {
      fallbackToFull("pat read");
      return;
    }
    shaUpdate(&gSha, otaPageBuf(), n);
    gPatOff += n;
    return;
  }

  // Step 3-6: clean UFS:ota.bin and open for write
  if (gStep == 3) {
    if (!staleList()) gStep = 4;
    return;
  }
  if (gStep == 4) {
    if (staleCloseNext()) return;
    gStep = 5;
    if (!issue("AT+QFDEL=\"UFS:ota.bin\"", 8000)) fallbackToFull("bin del");
    return;
  }
  if (gStep == 6) {
    if (!issue("AT+QFOPEN=\"UFS:ota.bin\",1", 8000)) fallbackToFull("bin open");
    return;
  }

  // Step 7: stream UFS:ota.pat -> OtaDelta -> UFS:ota.bin
  if (gStep == 7) {
    if (gPatOff >= gMan.delta_size) {
      if (!otaDeltaFinish(&gDelta)) {
        fallbackToFull(gDelta.err ? gDelta.err : "delta fin");
        return;
      }
      syncCloseHandle(&gHandle);
      syncCloseHandle(&gPatHandle);
      syncDelFile(kDeltaFile);
      gDelPat = false;
      copyClip(gFile, sizeof(gFile), "ota.bin");
      Serial.print("lte ota: delta applied (");
      Serial.print((unsigned long)gMan.delta_size);
      Serial.print(" B -> ");
      Serial.print((unsigned long)gSize);
      Serial.println(" B)");
      beginVerify();
      return;
    }
    uint32_t want = gMan.delta_size - gPatOff;
    if (want > 512u) want = 512u;
    snprintf(gCmd, sizeof(gCmd), "AT+QFREAD=%d,%lu", gPatHandle, (unsigned long)want);
    bool ok = false;
    if (lteBridgeModem().startCapture(gCmd, otaPageBuf(), 512, 8000)) {
      gWait = true;
      BG77Modem::Status cst;
      ok = spinStatus(8000, &cst) && cst == BG77Modem::Status::Ok;
    }
    uint16_t n = lteBridgeModem().captureLen();
    if (!ok || n != want) {
      fallbackToFull("pat read");
      return;
    }
    gPatOff += n;
    if (!otaDeltaFeed(&gDelta, otaPageBuf(), n)) {
      fallbackToFull(gDelta.err ? gDelta.err : "delta apply");
      return;
    }
    notePatchProgress();
  }
}

static void goClean(const char* why, bool del) {
  copyClip(gFailWhy, sizeof(gFailWhy), why);
  gDelBin = del;
  gPh = Ph::Clean;
  gStep = 0;
  gWait = false;
}

static void onChunk(uint16_t n) {
  uint8_t* buf = otaPageBuf();
  shaUpdate(&gSha, buf, n);
  gCrc16 = otaCrc16(buf, n, gCrc16);
  uint32_t crc = otaCrc32(buf, n, 0xFFFFFFFFu) ^ 0xFFFFFFFFu;
  if (gPage < kOtaMaxPages) otaPageCrcs()[gPage] = crc;
  if (gPage == 0 && n >= 8) {
    memcpy(gVec, buf, 8);
    gHaveVec = true;
  }
  gOff += n;
  gPage++;
  gTry = 0;
  noteProgress();
}

static void finishVerify() {
  uint8_t dig[32];
  shaFinal(&gSha, dig);
  if (memcmp(dig, gExpect, 32) != 0) {
    if (gDeltaMode) {
      fallbackToFull("rebuilt sha");
      return;
    }
    goClean("sha mismatch", true);
    return;
  }
  char why[64];
  if (!battHard(why, sizeof(why))) {
    goClean(why, false);
    return;
  }
  if (!gHaveVec) {
    goClean("vector", false);
    return;
  }
  OtaGate gate;
  if (!otaGate(gSize, gVec, &gate)) {
    goClean(gate.err[0] ? gate.err : "preflight", false);
    return;
  }
  if (gate.settings == OtaSettingsAct::Rewrite && gCrc16 == 0) {
    goClean("crc16 is 0", false);
    return;
  }
  // Download path only. `lte update local` has no manifest and skips this.
  if (gJob != Job::Local) {
    bool hashOk = memcmp(dig, gMan.sha256, 32) == 0;
    if (!sigOkNow() || !hashOk) {
      goClean("sig", true);
      return;
    }
    applyNextPub();
  }
  OtaFlashArgs args;
  memset(&args, 0, sizeof(args));
  args.image_size = gSize;
  args.page_count = gPages;
  args.crc16 = gCrc16;
  args.handle = (uint32_t)gHandle;
  args.old_size = gate.old_size;
  args.settings = gate.settings;
  copyClip(args.name, sizeof(args.name), gFile);
  setWord("ready");
  Serial.println("lte ota: ready");
  setWord("flashing");
  gBusy = true;
  saveOtaWay();
  otaEnterFlasher(args);
  fail("flash refused");
}

// Records how the image about to be flashed was obtained, so the next boot can add it to
// "lte update status". Best effort: a failed write only means the plain "flash ok <size>B".
static void saveOtaWay() {
  OtaWay w;
  memset(&w, 0, sizeof(w));
  if (gDeltaMode) {
    w.kind = OTA_WAY_DELTA;
    w.patch = gDeltaPatch ? gDeltaPatch : gMan.delta_size;
  } else if (gDeltaWhy[0]) {
    w.kind = OTA_WAY_FALLBACK;
    otaWayCleanReason(gDeltaWhy, w.reason, sizeof(w.reason));
  } else {
    w.kind = OTA_WAY_FULL;
  }
  char text[40];
  if (otaWayFormat(&w, text, sizeof(text))) lteBridgeOtaWaySave(text);
}

static void pumpVer() {
  BG77Modem::Status st;
  if (gWait) {
    if (!take(&st)) return;
    if (gStep == 0) {
      if (st != BG77Modem::Status::Ok || !qfopenHandle(httpStageBuf(), &gHandle)) {
        fail("qfopen");
        return;
      }
      gOff = 0;
      gPage = 0;
      gStep = 1;
      return;
    }
    if (gStep == 1) {
      if (st != BG77Modem::Status::Ok) {
        if (++gTry >= 3) {
          fail("qfseek");
          return;
        }
        lteBridgeModem().drainFor(50);
        gStep = 3;
        return;
      }
      gStep = 2;
      return;
    }
    if (gStep == 3) {
      gStep = 1;
      return;
    }
  }
  if (gOff >= gSize && gStep != 0) {
    finishVerify();
    return;
  }
  if (gStep == 0) {
    snprintf(gCmd, sizeof(gCmd), "AT+QFOPEN=\"UFS:%s\",2", gFile);
    if (!issue(gCmd, 8000)) fail("qfopen");
    return;
  }
  if (gStep == 1) {
    snprintf(gCmd, sizeof(gCmd), "AT+QFSEEK=%d,%lu,0", gHandle, (unsigned long)gOff);
    if (!issue(gCmd, 8000)) fail("qfseek");
    return;
  }
  if (gStep == 3) {
    if (!issue("AT", 2000)) fail("no AT");
    return;
  }
  uint32_t want = gSize - gOff;
  if (want > 4096u) want = 4096u;
  snprintf(gCmd, sizeof(gCmd), "AT+QFREAD=%d,%lu", gHandle, (unsigned long)want);
  // The 64-byte UART ring cannot survive a return to the mesh loop mid-body.
  bool ok = false;
  if (lteBridgeModem().startCapture(gCmd, otaPageBuf(), 4096, 8000)) {
    gWait = true;
    BG77Modem::Status cst;
    ok = spinStatus(8000, &cst) && cst == BG77Modem::Status::Ok;
  }
  uint16_t n = lteBridgeModem().captureLen();
  if (!ok || n != want) {
    if (++gTry >= 3) {
      char why[32];
      snprintf(why, sizeof(why), "read p%lu", (unsigned long)gPage);
      fail(why);
      return;
    }
    lteBridgeModem().drainFor(50);
    gStep = 3;
    return;
  }
  onChunk(n);
  gStep = 1;
}

static void addQflstBody(const char* raw) {
  if (!raw) return;
  const char* p = raw;
  while ((p = strstr(p, "+QFLST:"))) {
    const char* e = p;
    while (*e && *e != '\n' && *e != '\r') e++;
    char line[160];
    size_t n = (size_t)(e - p);
    if (n >= sizeof(line)) n = sizeof(line) - 1;
    memcpy(line, p, n);
    line[n] = 0;
    lteBridgeLastAdd(line);
    p = (*e) ? e + 1 : e;
  }
}

static void pumpLocal() {
  BG77Modem::Status st;
  if (gWait) {
    if (!take(&st)) return;
    if (gJob == Job::Ls) {
      // stopJob() rewrites lte last and clears the body, so add QFLST after it.
      if (st != BG77Modem::Status::Ok) {
        fail("qflst");
      } else {
        setResult("ufs: listed");
        succeed();
      }
      addQflstBody(httpStageBuf());
      return;
    }
    if (gJob == Job::Rm) {
      if (st == BG77Modem::Status::Ok || st == BG77Modem::Status::Error) {
        snprintf(gResult, sizeof(gResult), "ufs: removed %s", gFile);
        succeed();
      } else fail("qfdel");
      return;
    }
    if (gJob == Job::Clear) {
      gStep++;
      if (gStep >= 2) {
        setResult("ufs: cleared");
        gPendingDelete = false;
        succeed();
      }
      return;
    }
    // local flash
    if (gStep == 0) {
      uint32_t sz = 0;
      if (st != BG77Modem::Status::Ok || !qflstSize(httpStageBuf(), &sz)) {
        fail("no file");
        return;
      }
      gSize = sz;
      OtaGate gate;
      if (!otaGate(gSize, nullptr, &gate)) {
        fail(gate.err);
        return;
      }
      gPages = (gSize + kOtaPage - 1u) / kOtaPage;
      if (gHaveSha) {
        char why[48];
        if (!battHard(why, sizeof(why))) {
          fail(why);
          return;
        }
        beginVerify();
        return;
      }
      gStep = 1;
      return;
    }
    if (gStep == 1) {
      if (st != BG77Modem::Status::Ok || !qfopenHandle(httpStageBuf(), &gHandle)) {
        fail("no sha");
        return;
      }
      gStep = 2;
      return;
    }
    if (gStep == 2) {
      // handled by spin below; should not be waiting
      return;
    }
    if (gStep == 3) {
      gHandle = -1;
      if (!gHaveSha) {
        fail("no sha");
        return;
      }
      char why[48];
      if (!battHard(why, sizeof(why))) {
        fail(why);
        return;
      }
      beginVerify();
      return;
    }
  }
  if (gJob == Job::Ls) {
    if (!issue("AT+QFLST=\"UFS:*\"", 8000)) fail("qflst");
    return;
  }
  if (gJob == Job::Rm) {
    snprintf(gCmd, sizeof(gCmd), "AT+QFDEL=\"UFS:%s\"", gFile);
    if (!issue(gCmd, 8000)) fail("qfdel");
    return;
  }
  if (gJob == Job::Clear) {
    if (gStep == 0) {
      if (!issue("AT+QFDEL=\"UFS:ota.bin\"", 8000)) fail("qfdel");
    } else if (!issue("AT+QFDEL=\"UFS:ota.sha\"", 8000)) {
      fail("qfdel");
    }
    return;
  }
  if (gStep == 0) {
    snprintf(gCmd, sizeof(gCmd), "AT+QFLST=\"UFS:%s\"", gFile);
    if (!issue(gCmd, 8000)) fail("qflst");
    return;
  }
  if (gStep == 1) {
    if (!issue("AT+QFOPEN=\"UFS:ota.sha\",2", 8000)) fail("no sha");
    return;
  }
  if (gStep == 2) {
    static uint8_t shaBuf[96];
    snprintf(gCmd, sizeof(gCmd), "AT+QFREAD=%d,80", gHandle);
    memset(shaBuf, 0, sizeof(shaBuf));
    bool ok = false;
    if (lteBridgeModem().startCapture(gCmd, shaBuf, 80, 8000)) {
      gWait = true;
      BG77Modem::Status cst;
      ok = spinStatus(8000, &cst) && cst == BG77Modem::Status::Ok;
    }
    uint16_t n = lteBridgeModem().captureLen();
    if (n > 80) n = 80;
    shaBuf[n] = 0;
    char hex[65];
    if (!ok || !parseSha((const char*)shaBuf, gExpect, hex)) {
      gHaveSha = false;
    } else {
      memcpy(gShaHex, hex, 65);
      gHaveSha = true;
    }
    gStep = 3;
    snprintf(gCmd, sizeof(gCmd), "AT+QFCLOSE=%d", gHandle);
    if (!issue(gCmd, 8000)) fail("qfclose");
    return;
  }
}

static void pumpClean() {
  BG77Modem::Status st;
  if (gWait) {
    if (!take(&st)) return;
    if (gStep == 0) {
      gHandle = -1;
      gStep = 1;
      return;
    }
    fail(gFailWhy);
    return;
  }
  if (gStep == 0 && gHandle >= 0) {
    snprintf(gCmd, sizeof(gCmd), "AT+QFCLOSE=%d", gHandle);
    if (!issue(gCmd, 8000)) {
      gHandle = -1;
      gStep = 1;
    }
    return;
  }
  if (gDelBin) {
    snprintf(gCmd, sizeof(gCmd), "AT+QFDEL=\"UFS:%s\"", gFile[0] ? gFile : "ota.bin");
    gDelBin = false;
    gStep = 1;
    if (!issue(gCmd, 8000)) fail(gFailWhy);
    return;
  }
  fail(gFailWhy);
}

static void startJob(Job job) {
  gJob = job;
  gPh = Ph::Power;
  gStep = 0;
  gWait = false;
  gWaitUntil = 0;
  gT0 = millis();
  gRegDeniedSeen = false;
  gCtxReuse = (job == Job::Check || job == Job::Start) && lteBridgeCtxFresh();
  gAtTries = 0;
  gPw = false;
  gAbort = false;
  gBusy = true;
  gHandle = -1;
  gPatHandle = -1;
  gDelBin = false;
  gDelPat = false;
  gDeltaMode = false;
  gDeltaTried = false;
  gDeltaWhy[0] = 0;
  gDeltaPatch = 0;
  gHaveMan = false;
  gV2State = 0;
  gCandN = 0;
  gCand = 0;
  gCandSigBad = false;
  lteBridgeClearHold();
  setWord("checking");
  if (job == Job::Check || job == Job::Start) setResult("update: checking");
  else if (job == Job::Local) setResult("update: checking");
  else setResult("ufs: running");
  lteBridgeLastBegin("update", gResult);
}

void lteOtaBoot() {
  char text[64];
  otaPersistBoot(text, sizeof(text));
  gPendingDelete = otaPersistOk();
  {
    // Delta/full record written by the firmware that ran the last OTA (absent on older firmware).
    char way[40];
    if (lteBridgeOtaWayLoad(way, sizeof(way)) && otaPersistOk()) {
      OtaWay w;
      if (otaWayParse(way, &w)) {
        otaWayAppend(text, sizeof(text), &w);
        otaPersistSetText(text);
      }
    }
  }
  setWord("idle");
  Serial.print("lte ota: last flash: ");
  Serial.println(otaPersistText());
  if (gPendingDelete) {
    Serial.println("lte ota: UFS:ota.bin deletes on next check/start");
  }
}

void lteOtaNoteBoard(mesh::MainBoard* board) { gBoard = board; }

bool lteOtaBusy() { return gBusy; }

void lteOtaRequestAbort() { gAbort = true; }

void lteOtaApplyDefaults() {
  gUrl[0] = 0;
  gMinV = 3900;
  gOverride = false;
  memset(gPub, 0, sizeof(gPub));
  gStable = false;
  gAutoOn = false;
  gAutoHours = 24;
  gAutoAt = 0;
  gAutoHave = false;
  copyClip(gAutoLast, sizeof(gAutoLast), "none");
}

bool lteOtaLoadKey(const char* key, const char* val) {
  if (!key || !val) return false;
  if (strcmp(key, "ota_url") == 0) {
    char tmp[kUrlMax + 4];
    copyClip(tmp, sizeof(tmp), val);
    size_t n = strlen(tmp);
    while (n && (tmp[n - 1] == '\r' || tmp[n - 1] == ' ')) tmp[--n] = 0;
    if (tmp[0] && validOtaUrl(tmp)) copyClip(gUrl, sizeof(gUrl), tmp);
    else gUrl[0] = 0;
    return true;
  }
  if (strcmp(key, "ota_minv") == 0) {
    long mv = strtol(val, nullptr, 10);
    gMinV = (mv >= 3300 && mv <= 4300) ? (uint16_t)mv : 3900;
    return true;
  }
  if (strcmp(key, "ota_pub") == 0) {
    char tmp[80];
    copyClip(tmp, sizeof(tmp), val);
    size_t n = strlen(tmp);
    while (n && (tmp[n - 1] == '\r' || tmp[n - 1] == ' ' || tmp[n - 1] == '\t')) tmp[--n] = 0;
    const char* p = tmp;
    while (*p == ' ' || *p == '\t') p++;
    if (!p[0]) {
      gOverride = false;
      memset(gPub, 0, sizeof(gPub));
      return true;
    }
    uint8_t keyb[32];
    if (!otaHexToBytes(p, keyb, 32)) {
      gOverride = false;
      memset(gPub, 0, sizeof(gPub));
      return true;
    }
    memcpy(gPub, keyb, 32);
    gOverride = true;
    return true;
  }
  if (strcmp(key, "ota_channel") == 0) {
    gStable = (strcmp(val, "stable") == 0);
    return true;
  }
  if (strcmp(key, "ota_auto") == 0) {
    gAutoOn = (strcmp(val, "on") == 0);
    return true;
  }
  // ota_check is the current key. ota_auto_h is the old name; both set the
  // same hours. If a file has both, the later line wins.
  if (strcmp(key, "ota_check") == 0 || strcmp(key, "ota_auto_h") == 0) {
    long h = strtol(val, nullptr, 10);
    gAutoHours = (h >= 1 && h <= 720) ? (uint16_t)h : 24;
    return true;
  }
  return false;
}

void lteOtaCfgAppend(char* buf, size_t cap) {
  if (!buf || !cap) return;
  size_t n = strlen(buf);
  if (n >= cap) return;
  char pub[65];
  pub[0] = 0;
  if (gOverride) {
    for (int i = 0; i < 32; i++) snprintf(pub + i * 2, 3, "%02x", gPub[i]);
  }
  snprintf(buf + n, cap - n,
           "ota_url=%s\nota_minv=%u\nota_pub=%s\nota_auto=%s\nota_check=%u\nota_channel=%s\n", gUrl,
           (unsigned)gMinV, pub, gAutoOn ? "on" : "off", (unsigned)gAutoHours, gStable ? "stable" : "beta");
}

void lteOtaLoop() {
  if (!gBusy) return;
  feedWdt();
  lteBridgeModem().poll();
  if (gAbort) {
    stopJob("idle", "update: aborted");
    return;
  }
  if ((uint32_t)(millis() - gT0) > kSessionMs) {
    fail(gRegDeniedSeen ? "registration denied" : "timeout");
    return;
  }
  switch (gPh) {
    case Ph::Power: pumpPower(); break;
    case Ph::At: pumpAt(); break;
    case Ph::Del: pumpDel(); break;
    case Ph::Net: pumpNet(); break;
    case Ph::Man: pumpMan(); break;
    case Ph::Hash: pumpHash(); break;
    case Ph::DeltaHash: pumpDeltaHash(); break;
    case Ph::Dl: pumpDl(); break;
    case Ph::DeltaApply: pumpDeltaApply(); break;
    case Ph::Local: pumpLocal(); break;
    case Ph::Ver: pumpVer(); break;
    case Ph::Clean: pumpClean(); break;
  }
}

size_t lteOtaReportText(char* out, size_t cap) { return otaReportText(gPhaseWord, gResult, out, cap); }

static bool replyStatus(char* reply) {
  // Widths keep the line inside the 159-char reply. `lte update auto` has the last result.
  // After a check, include the signed manifest URL of the latest firmware when it fits.
  // While a job runs (download, verify, flash) the progress line below is kept.
  char line[220];
  if (!gBusy && gDefer < 0 && gHaveMan && gMan.url[0] && gVer[0]) {
    const char* kind = strstr(gResult, "available") ? "available" : (strstr(gResult, "current") ? "current" : nullptr);
    if (kind) {
      snprintf(line, sizeof(line), "update: %s %s %s", kind, gVer, gMan.url);
      if (strlen(line) <= 159) return lteBridgeReply(reply, line);
    }
  }
  const char* pub = gOverride ? "override" : "default";
  const char* au = gAutoOn ? "on" : "off";
  if (gHaveMan && gVer[0]) {
    snprintf(line, sizeof(line), "%s | %.32s | %.12s %lu | flash %.44s | pub=%s | auto=%s", gPhaseWord, gResult, gVer,
             (unsigned long)gSize, otaPersistText(), pub, au);
  } else {
    snprintf(line, sizeof(line), "%s | %.40s | flash %.44s | pub=%s | auto=%s", gPhaseWord, gResult, otaPersistText(),
             pub, au);
  }
  return lteBridgeReply(reply, line);
}

static void printHelp3() {
  int n = 0;
  const LteCliRow* rows = lteCliRows(&n);
  for (int i = 0; i < n; i++) {
    if (rows[i].page != 3 || !rows[i].help) continue;
    Serial.print("  ");
    Serial.println(rows[i].help);
  }
}

static const char kHelp3[] =
    "update check|start[ force]|status|auto|abort|clear|local [sha] [name] | ufs put|ls|rm | ota.url channel minv pubkey check auto";
static_assert(sizeof(kHelp3) <= 160, "kHelp3 must be <=159 chars");

static bool needIdle(char* reply) {
  lteBridgeReleaseIdle();
  const char* w = lteBridgeBusyWord();
  // hold: modem left on after ufs put or an idle AT session. OTA may use it.
  if (gBusy || !w || (strcmp(w, "-") != 0 && strcmp(w, "hold") != 0))
    return lteBridgeReply(reply, "Err - lte busy");
  return false;
}

static bool gateNow(char* reply);

// A portal command runs inside the check-in session, which owns the modem, so
// needIdle() would refuse it. Accept a check/start there and run it after the
// check-in ends. A job that is already running still answers busy.
static bool deferInCheckin(int8_t kind, char* reply) {
  if (!lteCheckinWorkerCli()) return false;
  if (gBusy) return lteBridgeReply(reply, "Err - lte busy");
  if (gateNow(reply)) return true;
  if (gDefer < kind) gDefer = kind;  // start wins over check
  setResult(gDefer == 1 ? "update: start queued after check-in" : "update: check queued after check-in");
  return lteBridgeReply(reply, gDefer == 1 ? "OK started - read: lte update status" : "OK checking - read: lte update status");
}

bool lteOtaDeferredPending() { return gDefer >= 0 && !gBusy; }

bool lteOtaRunDeferred() {
  if (gDefer < 0 || gBusy) return false;
  int8_t k = gDefer;
  lteBridgeReleaseIdle();
  const char* w = lteBridgeBusyWord();
  if (!w || (strcmp(w, "-") != 0 && strcmp(w, "hold") != 0)) return false;
  gDefer = -1;
  Serial.println(k == 1 ? "lte ota: portal start after check-in" : "lte ota: portal check after check-in");
  return lteOtaBegin(k == 1 ? 1 : 0);
}

static bool gateNow(char* reply) {
  OtaGate gate;
  if (!otaGate(0, nullptr, &gate)) {
    char line[120];
    snprintf(line, sizeof(line), "Err - %s", gate.err);
    return lteBridgeReply(reply, line);
  }
  return false;
}

// Kept so call sites stay. Always allows the command.
static bool battNow(char* reply) {
  (void)reply;
  return false;
}

static bool cmdUfsPut(char* args, char* reply) {
  while (*args == ' ') args++;
  char name[44];
  size_t i = 0;
  while (*args && *args != ' ' && i + 1 < sizeof(name)) name[i++] = *args++;
  name[i] = 0;
  while (*args == ' ') args++;
  if (!validName(name)) return lteBridgeReply(reply, "Err - bad name");
  char* end = nullptr;
  unsigned long sz = strtoul(args, &end, 10);
  if (end == args || *end || sz < 1 || sz > 0x200000UL) return lteBridgeReply(reply, "Err - bad size");
  if (needIdle(reply)) return true;
  BG77Modem& m = lteBridgeModem();
  Serial.println("ufs: power");
  if (m.isOff()) {
    if (!m.startPowerOn()) return lteBridgeReply(reply, "Err - power on");
  }
  uint32_t t0 = millis();
  while (!m.isReady()) {
    feedWdt();
    m.poll();
    if ((uint32_t)(millis() - t0) > 40000UL) {
      lteBridgeHoldModem(30000);
      return lteBridgeReply(reply, "Err - no modem");
    }
  }
  BG77Modem::Status st = BG77Modem::Status::None;
  auto spinAt = [&](const char* cmd, uint32_t ms) -> BG77Modem::Status {
    if (!m.startAt(cmd, ms)) return BG77Modem::Status::Error;
    uint32_t a = millis();
    while ((uint32_t)(millis() - a) < ms + 500UL) {
      feedWdt();
      m.poll();
      BG77Modem::Status s = m.takeStatus();
      if (s != BG77Modem::Status::Pending && s != BG77Modem::Status::None) return s;
    }
    return BG77Modem::Status::Timeout;
  };
  st = spinAt("AT", 2000);
  if (st != BG77Modem::Status::Ok) {
    lteBridgeHoldModem(30000);
    return lteBridgeReply(reply, "Err - no AT");
  }
  (void)spinAt("ATE0", 3000);
  bool noack = false;
  snprintf(gCmd, sizeof(gCmd), "AT+QFUPL=\"UFS:%s\",%lu,60,1", name, sz);
  st = spinAt(gCmd, 20000);
  if (st == BG77Modem::Status::Error) {
    snprintf(gCmd, sizeof(gCmd), "AT+QFUPL=\"UFS:%s\",%lu,60", name, sz);
    st = spinAt(gCmd, 20000);
    noack = true;
  }
  if (st != BG77Modem::Status::Connect) {
    Serial.println("ufs: err connect");
    lteBridgeHoldModem(30000);
    return lteBridgeReply(reply, "Err - ufs connect");
  }
  Serial.println(noack ? "ufs: CONNECT noack" : "ufs: CONNECT");
  Serial.flush();
  uint32_t sent = 0;
  uint32_t tEnd = millis() + 600000UL;
  bool failed = false;
  while (sent < sz) {
    feedWdt();
    if ((int32_t)(millis() - tEnd) >= 0) {
      failed = true;
      break;
    }
    uint32_t chunk = sz - sent;
    if (noack) {
      if (chunk > 256) chunk = 256;
    } else if (chunk > 1024) {
      chunk = 1024;
    }
    uint32_t got = 0;
    uint32_t tw = millis();
    while (got < chunk) {
      feedWdt();
      if ((uint32_t)(millis() - tw) > 20000UL) {
        failed = true;
        break;
      }
      if (!Serial.available()) continue;
      int c = Serial.read();
      if (c < 0) continue;
      Serial1.write((uint8_t)c);
      got++;
    }
    if (failed) break;
    sent += got;
    // Ackmode sends 'A' after each full 1024-byte block. A short tail is not
    // acked; +QFUPL follows it. Do not drain that tail or the result is lost.
    if (!noack && chunk == 1024) {
      uint32_t ta = millis();
      bool ack = false;
      while ((uint32_t)(millis() - ta) < 10000UL) {
        feedWdt();
        if (!Serial1.available()) continue;
        int c = Serial1.read();
        Serial.write((uint8_t)c);
        if (c == 'A') {
          ack = true;
          break;
        }
      }
      if (!ack) {
        failed = true;
        break;
      }
    } else if (noack && sent < sz) {
      uint32_t ts = millis();
      while ((uint32_t)(millis() - ts) < 20UL) feedWdt();
      while (Serial1.available()) Serial.write((uint8_t)Serial1.read());
    }
  }
  if (failed || sent != sz) {
    Serial.println("ufs: err transfer");
    lteBridgeHoldModem(30000);
    return lteBridgeReply(reply, "Err - ufs transfer");
  }
  char line[80];
  char hold[80];
  size_t n = 0;
  hold[0] = 0;
  t0 = millis();
  bool gotOk = false;
  while ((uint32_t)(millis() - t0) < 30000UL && !gotOk) {
    feedWdt();
    if (!Serial1.available()) continue;
    int c = Serial1.read();
    Serial.write((uint8_t)c);
    if (c == '\r') continue;
    if (c == '\n') {
      line[n] = 0;
      if (strstr(line, "+QFUPL:")) {
        size_t k = 0;
        while (line[k] && k + 1 < sizeof(hold)) {
          hold[k] = line[k];
          k++;
        }
        hold[k] = 0;
      } else if (hold[0] && strcmp(line, "OK") == 0) {
        gotOk = true;
      }
      n = 0;
    } else if (n + 1 < sizeof(line)) {
      line[n++] = (char)c;
    }
  }
  uint32_t up = 0;
  uint16_t xorv = 0;
  if (!hold[0] || !otaParseQfupl(hold, &up, &xorv)) {
    Serial.println("ufs: err parse");
    lteBridgeHoldModem(30000);
    return lteBridgeReply(reply, "Err - ufs parse");
  }
  Serial.print("ufs: done ");
  Serial.print(up);
  Serial.print(" ");
  char hex[8];
  snprintf(hex, sizeof(hex), "%04x", (unsigned)xorv);
  Serial.println(hex);
  Serial.flush();
  if (up != sz) {
    lteBridgeHoldModem(30000);
    return lteBridgeReply(reply, "Err - ufs size");
  }
  lteBridgeHoldModem(180000);
  return lteBridgeReply(reply, "OK");
}

static void armFetch() {
  copyClip(urlBuf(), urlCap(), manifestUrl());
  gHops = 0;
  copyClip(gFile, sizeof(gFile), "ota.bin");
}

bool lteOtaAutoEnabled() { return gAutoOn; }

uint16_t lteOtaAutoHours() { return gAutoHours; }

bool lteOtaAutoDue(uint32_t nowMs) {
  if (!gAutoOn) return false;
  if (!gAutoHave) return true;
  uint32_t iv = (uint32_t)gAutoHours * 3600000UL;
  return (uint32_t)(nowMs - gAutoAt) >= iv;
}

void lteOtaAutoStamp(uint32_t nowMs) {
  gAutoAt = nowMs;
  gAutoHave = true;
}

void lteOtaSetAuto(bool on) {
  gAutoOn = on;
  lteBridgeSaveCfg();
}

bool lteOtaSetAutoHours(unsigned hours) {
  if (hours < 1 || hours > 720) return false;
  gAutoHours = (uint16_t)hours;
  lteBridgeSaveCfg();
  return true;
}

bool lteOtaBegin(int kind) {
  if (gBusy) return false;
  // Kinds 3 and 4 were text-message check/start. Reject them and leave the
  // gap so auto stays 5. Unknown kinds still fall through to a manual check.
  if (kind == 3 || kind == 4) return false;
  Job job = Job::Check;
  gPol = Pol::Manual;
  if (kind == 1) {
    job = Job::Start;
  } else if (kind == 2) {
    job = Job::Start;
    gPol = Pol::Force;
  } else if (kind == 5) {
    job = Job::Start;
    gPol = Pol::Auto;
  }
  armFetch();
  startJob(job);
  return true;
}

bool lteOtaHandleCli(char* command, char* reply, bool remote, bool adminAuth) {
  if (!command || !reply) return false;
  if (strcmp(command, "lte help 3") == 0) {
    if (!remote) printHelp3();
    return lteBridgeReply(reply, kHelp3);
  }
  if (strncmp(command, "get lte.ota.", 12) == 0) {
    const char* k = command + 12;
    if (strcmp(k, "url") == 0) {
      char b[160];
      if (!gUrl[0]) {
        snprintf(b, sizeof(b), "(default) %s", manifestUrl());
        if (!remote) Serial.println(b);
        return lteBridgeReply(reply, b);
      }
      if (!remote) Serial.println(gUrl);
      if (strlen(gUrl) > 159) {
        snprintf(b, sizeof(b), "url %u chars", (unsigned)strlen(gUrl));
        return lteBridgeReply(reply, b);
      }
      return lteBridgeReply(reply, gUrl);
    }
    if (strcmp(k, "channel") == 0) return lteBridgeReply(reply, gStable ? "stable" : "beta");
    if (strcmp(k, "auto") == 0) return lteBridgeReply(reply, gAutoOn ? "on" : "off");
    if (strcmp(k, "check") == 0 || strcmp(k, "auto.hours") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%u", (unsigned)gAutoHours);
      return lteBridgeReply(reply, b);
    }
    if (strcmp(k, "minv") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%u", (unsigned)gMinV);
      return lteBridgeReply(reply, b);
    }
    if (strcmp(k, "pubkey") == 0) {
      const uint8_t* p = activePub();
      char b[40];
      snprintf(b, sizeof(b), "%s ed25519 %02x%02x%02x%02x...", gOverride ? "override" : "default", p[0], p[1],
               p[2], p[3]);
      return lteBridgeReply(reply, b);
    }
    return lteBridgeReply(reply, "Err - unknown lte key");
  }
  if (strncmp(command, "set lte.ota.", 12) == 0) {
    const char* rest = command + 12;
    if (strncmp(rest, "url", 3) == 0 && (rest[3] == 0 || rest[3] == ' ')) {
      if (remote && !adminAuth) return lteBridgeReply(reply, "Err - not allowed remotely");
      const char* v = (rest[3] == ' ') ? rest + 4 : "";
      while (*v == ' ') v++;
      if (*v == 0 || strcmp(v, "-") == 0) gUrl[0] = 0;
      else if (!validOtaUrl(v)) return lteBridgeReply(reply, "Err - https only");
      else copyClip(gUrl, sizeof(gUrl), v);
      if (!lteBridgeSaveCfg()) return lteBridgeReply(reply, "Err - prefs");
      return lteBridgeReply(reply, "OK");
    }
    if (strncmp(rest, "minv ", 5) == 0) {
      long mv = strtol(rest + 5, nullptr, 10);
      if (mv < 3300 || mv > 4300) return lteBridgeReply(reply, "Err - 3300..4300");
      gMinV = (uint16_t)mv;
      if (!lteBridgeSaveCfg()) return lteBridgeReply(reply, "Err - prefs");
      return lteBridgeReply(reply, "OK");
    }
    if (strncmp(rest, "pubkey", 6) == 0 && (rest[6] == 0 || rest[6] == ' ')) {
      if (remote && !adminAuth) return lteBridgeReply(reply, "Err - not allowed remotely");
      const char* v = (rest[6] == ' ') ? rest + 7 : "";
      while (*v == ' ') v++;
      // `none` must not turn verification off. `-` and `default` drop the override.
      if (strcmp(v, "none") == 0) return lteBridgeReply(reply, "Err - key required");
      if (strcmp(v, "-") == 0 || strcmp(v, "default") == 0) {
        gOverride = false;
        memset(gPub, 0, sizeof(gPub));
        if (!lteBridgeSaveCfg()) return lteBridgeReply(reply, "Err - prefs");
        return lteBridgeReply(reply, "OK");
      }
      uint8_t key[32];
      if (!otaHexToBytes(v, key, 32)) return lteBridgeReply(reply, "Err - 64 hex chars");
      memcpy(gPub, key, 32);
      gOverride = true;
      if (!lteBridgeSaveCfg()) return lteBridgeReply(reply, "Err - prefs");
      return lteBridgeReply(reply, "OK");
    }
    if (strncmp(rest, "channel", 7) == 0 && (rest[7] == 0 || rest[7] == ' ')) {
      // Allowed from the portal too (remoteCmdAllowed passes only beta|stable).
      // Only the two built-in channels are accepted below; never a URL.
      const char* v = (rest[7] == ' ') ? rest + 8 : "";
      while (*v == ' ') v++;
      if (strcmp(v, "beta") == 0) gStable = false;
      else if (strcmp(v, "stable") == 0) gStable = true;
      else return lteBridgeReply(reply, "Err - beta|stable");
      if (!lteBridgeSaveCfg()) return lteBridgeReply(reply, "Err - prefs");
      return lteBridgeReply(reply, "OK");
    }
    if ((strncmp(rest, "check", 5) == 0 && (rest[5] == 0 || rest[5] == ' ')) ||
        (strncmp(rest, "auto.hours", 10) == 0 && (rest[10] == 0 || rest[10] == ' '))) {
      const char* v = (rest[0] == 'c') ? (rest[5] == ' ' ? rest + 6 : "") : (rest[10] == ' ' ? rest + 11 : "");
      while (*v == ' ') v++;
      if (*v < '0' || *v > '9') return lteBridgeReply(reply, "Err - 1..720");
      char* end = nullptr;
      long h = strtol(v, &end, 10);
      if (end == v || (end && *end) || h < 1 || h > 720) return lteBridgeReply(reply, "Err - 1..720");
      gAutoHours = (uint16_t)h;
      if (!lteBridgeSaveCfg()) return lteBridgeReply(reply, "Err - prefs");
      return lteBridgeReply(reply, "OK");
    }
    if (strncmp(rest, "auto", 4) == 0 && (rest[4] == 0 || rest[4] == ' ')) {
      const char* v = (rest[4] == ' ') ? rest + 5 : "";
      while (*v == ' ') v++;
      if (strcmp(v, "on") == 0) gAutoOn = true;
      else if (strcmp(v, "off") == 0) gAutoOn = false;
      else return lteBridgeReply(reply, "Err - on|off");
      if (!lteBridgeSaveCfg()) return lteBridgeReply(reply, "Err - prefs");
      return lteBridgeReply(reply, "OK");
    }
    return lteBridgeReply(reply, "Err - unknown lte key");
  }
  if (isWord(command, "lte ufs")) {
    if (remote) return lteBridgeReply(reply, "Err - serial only");
    const char* rest = command + 7;
    while (*rest == ' ') rest++;
    if (strcmp(rest, "ls") == 0) {
      if (needIdle(reply)) return true;
      copyClip(gFile, sizeof(gFile), "*");
      gPol = Pol::Manual;
      startJob(Job::Ls);
      return lteBridgeReply(reply, "OK - read: lte last");
    }
    if (strncmp(rest, "rm ", 3) == 0) {
      char name[44];
      copyClip(name, sizeof(name), rest + 3);
      if (!validName(name)) return lteBridgeReply(reply, "Err - bad name");
      if (needIdle(reply)) return true;
      copyClip(gFile, sizeof(gFile), name);
      gPol = Pol::Manual;
      startJob(Job::Rm);
      return lteBridgeReply(reply, "OK - read: lte update status");
    }
    if (strncmp(rest, "put ", 4) == 0) return cmdUfsPut((char*)rest + 4, reply);
    return lteBridgeReply(reply, "Err - ufs put|ls|rm");
  }
  if (!isWord(command, "lte update")) return false;
  const char* rest = command + 10;
  while (*rest == ' ') rest++;
  if (*rest == 0) return lteBridgeReply(reply, "Err - update check|start|status|auto|abort|clear|local");
  if (strcmp(rest, "status") == 0) return replyStatus(reply);
  if (strcmp(rest, "auto") == 0) {
    char b[96];
    snprintf(b, sizeof(b), "auto=%s check=%u last=%.48s", gAutoOn ? "on" : "off", (unsigned)gAutoHours, gAutoLast);
    return lteBridgeReply(reply, b);
  }
  if (strcmp(rest, "abort") == 0) {
    if (!gBusy && gDefer >= 0) {
      gDefer = -1;
      setResult("update: queued check or start canceled");
      return lteBridgeReply(reply, "OK - canceled");
    }
    if (!gBusy) return lteBridgeReply(reply, "Err - nothing running");
    if (strcmp(gPhaseWord, "flashing") == 0) return lteBridgeReply(reply, "Err - flashing");
    gAbort = true;
    return lteBridgeReply(reply, "OK - aborting");
  }
  if (strcmp(rest, "check") == 0) {
    if (deferInCheckin(0, reply)) return true;
    if (needIdle(reply)) return true;
    if (gateNow(reply)) return true;
    gPol = Pol::Manual;
    armFetch();
    startJob(Job::Check);
    return lteBridgeReply(reply, "OK checking - read: lte update status");
  }
  if (strcmp(rest, "start") == 0 || strncmp(rest, "start ", 6) == 0) {
    bool force = false;
    if (rest[5] != 0) {
      const char* a = rest + 5;
      while (*a == ' ') a++;
      if (strcmp(a, "force") != 0) return lteBridgeReply(reply, "Err - update start [force]");
      if (remote && !adminAuth) return lteBridgeReply(reply, "Err - serial only");
      force = true;
    }
    if (!force && deferInCheckin(1, reply)) return true;
    if (needIdle(reply)) return true;
    if (battNow(reply)) return true;
    if (gateNow(reply)) return true;
    gPol = force ? Pol::Force : Pol::Manual;
    armFetch();
    startJob(Job::Start);
    return lteBridgeReply(reply, "OK started - read: lte update status");
  }
  if (strcmp(rest, "clear") == 0) {
    if (needIdle(reply)) return true;
    copyClip(gFile, sizeof(gFile), "ota.bin");
    gPol = Pol::Manual;
    startJob(Job::Clear);
    return lteBridgeReply(reply, "OK - read: lte update status");
  }
  if (isWord(rest, "local")) {
    if (remote) return lteBridgeReply(reply, "Err - serial only");
    const char* a = rest + 5;
    while (*a == ' ') a++;
    gHaveSha = false;
    copyClip(gFile, sizeof(gFile), "ota.bin");
    if (*a) {
      char sha[80];
      char name[44];
      sha[0] = 0;
      name[0] = 0;
      size_t i = 0;
      while (*a && *a != ' ' && i + 1 < sizeof(sha)) sha[i++] = *a++;
      sha[i] = 0;
      while (*a == ' ') a++;
      if (*a) {
        copyClip(name, sizeof(name), a);
        if (!validName(name)) return lteBridgeReply(reply, "Err - bad name");
        copyClip(gFile, sizeof(gFile), name);
      }
      if (sha[0] && !parseSha(sha, gExpect, gShaHex)) return lteBridgeReply(reply, "Err - sha256");
      if (sha[0]) gHaveSha = true;
    }
    if (needIdle(reply)) return true;
    if (battNow(reply)) return true;
    if (gateNow(reply)) return true;
    gPol = Pol::Manual;
    startJob(Job::Local);
    return lteBridgeReply(reply, "OK started - read: lte update status");
  }
  return lteBridgeReply(reply, "Err - update check|start|status|auto|abort|clear|local");
}

#endif
