#include <Arduino.h>

#if defined(LTE_CHECKIN) && LTE_CHECKIN

#include "LteCheckin.h"
#include "GpsLoc.h"
#include "ClockSync.h"
#include "HttpRedirect.h"
#include "SmsAuth.h"
#include "TlsSetup.h"
#if defined(LTE_OTA) && LTE_OTA
#include "LteOta.h"
#endif

#include <Adafruit_LittleFS.h>
#include <MeshCore.h>
#include <helpers/nrf52/BG77Modem.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Status JSON (buildStatusJson), extra location keys when meaningful:
//   loc_src   string  "gps" | "manual" | "none"
//             gps    = exact fix in the LTE-only store (this boot, or fix_lat/fix_lon
//                      reloaded from /lte.cfg). Never copied into node_lat/node_lon.
//             manual = prefs node lat/lon (coarse cell from GPS, or typed by hand)
//             none   = no exact fix and no stored node location
//   lat, lon  number  WGS84 degrees, 6 decimal places. Exact when loc_src is gps.
//                     Omitted when loc_src is none.
//   loc_hdop  number  1 decimal. Only after a fix taken this boot (not after reload).
//   loc_sats  number  same
//   loc_age_s number  seconds since that fix. Same: omitted until a new fix this boot.
//   loc_mesh  string  "coarse" | "off" (lte.gps.mesh). Always present.
//   loc_res   string  ok|moved|unchanged|nofix|poor|lowbatt|modem|off|aborted
//                     (omit if no auto-location run yet)
//   loc_req   string  "server"|"sms" on a follow-up check-in answering a locate request
// Wake codes: 0 timer, 1 boot, 2 sms, 3 locate follow-up.
// A check-in that becomes due while a GPS run is in progress waits until Idle.
//
// Exact vs coarse: serial, LTE check-in JSON, a dashboard cli job
// (lteCheckinWorkerCli), and an authenticated mesh admin may carry the exact
// fix. Mesh adverts stay a grid cell (lte.gps.mesh=coarse) or nothing (off).
// Guests and read-only never get the exact fix. The cell is deterministic
// (no noise). The advert is sent only when the cell changes. A cell still
// reveals the area to about lte.gps.grid metres.
//
// Admin GET_TELEMETRY (lteCheckinTelemSnapshot) may add the same cached exact
// fix on a fixed LPP channel. That call only reads RAM. It does not power the
// modem, send AT, or sample the ADC. Guest, read-only, read-write, and the
// subscription push path do not get those channels.

using Adafruit_LittleFS_Namespace::FILE_O_READ;
using Adafruit_LittleFS_Namespace::FILE_O_WRITE;
using Adafruit_LittleFS_Namespace::File;

#ifndef FIRMWARE_NAME
#define FIRMWARE_NAME "MeshCore RAK LTE Repeater"
#endif
#ifndef FORK_VERSION
#define FORK_VERSION "1.0.0-beta.1"
#endif
#ifndef FORK_BUILD_ID
#define FORK_BUILD_ID "unknown"
#endif
#ifndef FORK_BUILD_DATE
#define FORK_BUILD_DATE "unknown"
#endif
#ifndef FW_OTA_SEQ
#define FW_OTA_SEQ 0
#endif
#ifndef MESHCORE_UPSTREAM
#define MESHCORE_UPSTREAM "v1.19.0"
#endif

// SMS status uses the semver only. Check-in JSON adds the name, seq, and build.
static const char* kFw = FORK_VERSION;
static const char* kCfgPath = "/lte.cfg";
static const char* kPendPath = "/lte.pending";

#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
#define LTE_SMS_ANY 1
// GUESS, not bench-confirmed. RF Bench sketch used the shorter "AT+CNMI=1,1,1".
// Quectel's 5-parameter text-mode form below stores the SMS and emits +CMTI.
static const char* kCnmi = "AT+CNMI=2,1,0,0,0";
// GUESS from the RF Bench note / 3GPP eDRX table: "0101" is 81.92 s on LTE-M.
// The network may grant a different cycle; +CEDRXP is logged and not enforced.
static const char* kEdrx = "AT+CEDRXS=2,4,\"0101\"";
#else
// Inbox parse + loc poll run even when eDRX SMS is compiled out.
#define LTE_SMS_ANY 1
#endif

static const uint32_t kBootDelayMs = 60000UL;
static const uint32_t kSessionMs = 180000UL;
static const uint32_t kListenBringupMs = 120000UL;
static const uint32_t kShutMs = 30000UL;
static const uint32_t kLowRetryMs = 3600000UL;
static const uint32_t kListenRetryMs = 900000UL;
static const uint32_t kSmsGapMs = 45000UL;
static const uint32_t kSmsHourMs = 3600000UL;
static const int kSmsPerHour = 8;
static const int kMinInterval = 60;
static const int kMaxInterval = 604800;
static const uint32_t kBackoffMinMs = 300000UL; // 5 min, then 10, 20, ... cap at interval
static const int kMaxAllow = 4;
static const int kMaxPending = 4;
static const int kMaxAcks = 6;
static const int kMaxInbox = 4;

#ifndef LTE_DEFAULT_URL
#define LTE_DEFAULT_URL "https://worker.example"
#endif
#ifndef LTE_DEFAULT_ID
#define LTE_DEFAULT_ID "device-id"
#endif
#ifndef LTE_DEFAULT_TOKEN
#define LTE_DEFAULT_TOKEN "REPLACE_WITH_DEVICE_KEY"
#endif
#ifndef LTE_DEFAULT_APN
#define LTE_DEFAULT_APN ""
#endif
#ifndef LTE_DEFAULT_INTERVAL_SEC
#define LTE_DEFAULT_INTERVAL_SEC 43200
#endif
#ifndef LTE_MIN_BATT_MV
#define LTE_MIN_BATT_MV 3400
#endif

enum class Mode : uint8_t { Off, Periodic, Sms };
enum class Phase : uint8_t {
  Idle,
  Powering,
  Bringup,
  ListenCfg,
  Listening,
  Checkin,
  Http,
  Sms,
  Shutting,
  Bench
};
enum class Goal : uint8_t { None, Listen, Checkin };
enum class BenchKind : uint8_t { None, Test, TestScan, Gps, At };
enum class GpsRunKind : uint8_t { Boot, Periodic, Locate };
enum class LocPoll : uint8_t { None, Cmgf, Cscs, Cmgl, Del };
enum class LocReq : uint8_t { None, Server, Sms };
enum class LocRes : uint8_t {
  None,
  Ok,
  Moved,
  Unchanged,
  Nofix,
  Poor,
  Lowbatt,
  Modem,
  Off,
  Aborted
};
enum class HSub : uint8_t {
  Prep,
  UrlWait,
  UrlPause,
  UrlWrite,
  VerbWait,
  VerbPause,
  VerbWrite,
  CodeWait,
  ReadWait,
  ReadArm,
  ReadDone,
  RedirWait
};

static Adafruit_LittleFS* gFs = nullptr;
static char gMeshVer[24] = FORK_VERSION;
static void (*gExec)(char* cmd, char* reply) = nullptr;

static char gUrl[120];
static char gId[40];
static char gToken[88];
static char gApn[64];
static char gAllow[88];
static char gPass[36];
static uint32_t gInterval = LTE_DEFAULT_INTERVAL_SEC;
static uint16_t gMinV = LTE_MIN_BATT_MV;
static Mode gMode = Mode::Periodic;

static char gSessUrl[120];
static char gSessId[40];
static char gSessToken[88];
static char gSessApn[64];
static char gHost[128];

static BG77Modem gModem;
static Phase gPhase = Phase::Idle;
#if defined(LTE_OTA) && LTE_OTA
// After a serial `lte ufs put`, keep the modem Ready so the next OTA command
// does not pulse PWRKEY (that toggles a running BG77 off).
static bool gOtaHold = false;
static uint32_t gOtaHoldUntil = 0;
#endif
static Goal gGoal = Goal::None;
static int gStep = 0;
static bool gAwait = false;
static int gAtTries = 0;
static uint32_t gWaitUntil = 0;
static uint32_t gSessionT0 = 0;
static uint32_t gShutT0 = 0;
static uint32_t gNextDue = 0;
static uint32_t gNextListen = 0;
static bool gBootWake = true;
static bool gSmsWake = false;
static bool gForceCheckin = false;
static int gWakeCode = 0;

static bool gSuppressed = false;
static bool gLoggedToken = false;
static bool gLoggedSmsOff = false;
static uint16_t gLastMv = 0;
static uint32_t gLastVsample = 0;
static uint16_t gIdleMv = 0;
static uint16_t gLoadMv = 0;

static int gCsq = 99;
static bool gHaveRf = false;
static int gRsrp = 0;
static int gRsrq = 0;
static int gReg = -1;
static char gOp[32];
static char gIp[48];
static char gModemFw[40];
static char gImei[20];
static char gLastResult[48];
static uint32_t gLastDoneMs = 0;
static bool gHaveCheckin = false;
static uint32_t gLastOkMs = 0;
static uint8_t gFailCount = 0;
static uint32_t gBackoffMs = 0;
static bool gLoggedCfg = false;
static bool gForcedOff = false;
static bool gAborting = false;

static BenchKind gBench = BenchKind::None;
static int gBenchStep = 0;
static int gBenchTries = 0;
static bool gAtPass = false;
static bool gCpinMissing = false;
static char gAtPending[140];
static uint32_t gAtTimeoutMs = 10000;
static uint32_t gAtIdleMs = 120000;
static uint32_t gAtIdleDeadline = 0;
static uint32_t gGpsDeadline = 0;
static uint32_t gGpsTimeoutMs = 300000UL;
static bool gGpsFix = false;
static int gGpsTries = 0;
static bool gGpsAlready = false;
static uint32_t gGpsProgMs = 0;
static char gGpsErr[72];
static char gGpsExtra[160];
static bool gGpsOn = true;
// lte.clock.auto: GNSS fix / network time set the mesh clock (no RTC battery).
static bool gClockAuto = true;
static uint32_t (*gClockGet)() = nullptr;
static void (*gClockSet)(uint32_t epoch) = nullptr;
static bool (*gClockManual)() = nullptr;
static uint32_t gGpsIntHours = 12;
static uint32_t gGpsMoveM = 200;
enum class GpsMesh : uint8_t { Off, Coarse };
static GpsMesh gGpsMesh = GpsMesh::Coarse;
static uint32_t gGpsGridM = 1000;
static bool gGpsAuto = false;
static GpsRunKind gGpsRunKind = GpsRunKind::Boot;
static GpsRunKind gGpsSchedKind = GpsRunKind::Boot;
static uint32_t gGpsNextMs = 0;
static bool gGpsWaitBoot = true;
static uint8_t gGpsRetryLeft = 3;
static char gGpsAutoSummary[96];
static LocRes gLocRes = LocRes::None;
static LocReq gLocReq = LocReq::None;
static LocReq gLocReqJson = LocReq::None;
static uint32_t gLocEndedMs = 0;
static bool gLocateWake = false;
static LocPoll gLocPoll = LocPoll::None;
static int gLocDelIdx = 0;
static bool gGpsSawPoor = false;
static float gGpsPoorHdop = 0;
static int gGpsPoorSats = 0;
static GpsFix gGpsCurFix;
// LTE-only exact fix. Never written to node_lat/node_lon or sensors.
// fix_lat/fix_lon persist; hdop, sats and gExactMs are RAM (this boot only).
static double gExactLat = 0;
static double gExactLon = 0;
static float gExactAlt = 0;  // RAM only; 0 after reboot (not stored in /lte.cfg)
static bool gExactValid = false;
static bool gExactFresh = false;
static float gExactHdop = 0;
static int gExactSats = 0;
static uint32_t gExactMs = 0;
// Mesh-visible last/gps text stays in gLastHead/gLastBody/gGpsAutoSummary/gGpsExtra.
// These overlays are shown only when exactAllowed() (serial, dashboard cli,
// or authenticated mesh admin).
static char gExactHead[96];
static char gExactBody[512];
static char gExactSummary[96];
static bool gExactOverlay = false;
static bool (*gGetStored)(double* lat, double* lon) = nullptr;
static bool (*gApplyLoc)(double lat, double lon) = nullptr;
static char gAtShown[44];
static bool gWorkerCli = false;
static bool gAdminAuth = false;
static bool gUserCheckin = false;
static char gLastKind[12];
// Head is one line. Body is the paged detail. 2048 so `lte test` can keep the
// full AT+QCFG="band" hex masks (RAM use on this image is well under half).
static char gLastHead[96];
static char gLastBody[2048];

static bool gReboot = false;
static bool gPowerOff = false;

static char gCmd[160];
static char gHttp[1400];
static uint16_t gHttpLen = 0;
static char gJson[960];
// One URL for check-in and OTA (redirects up to 2048). Not on the stack.
static char gActiveUrl[HTTP_URL_MAX + 1];
// QHTTPREAD capture for a redirect body. OTA uses the same buffer.
static uint8_t gCap[2560];
static int gHops = 0;
static bool gUseAbs = false;
static int gRedirCode = 0;
static int gSmsUpd = 0;
static bool gTlsVerify = true;
static char gSmsKey[65];
static uint32_t gSmsCtr = 0;
static uint32_t gCaLen = 0;
static uint16_t gCaXor = 0;
static bool gCaHave = false;
static TlsDrive gTls;
static bool gTlsSaw = false;
static int gCfgStep = 0;
static_assert(sizeof(gJson) + 400 <= sizeof(gHttp), "HTTP buffer must fit headers+JSON");
static HSub gHsub = HSub::Prep;
static int gHttpPhase = 0; // 0 deferred, 1 status, 2 get, 3 acks, 4 done
static int gHttpIndex = 0;
static bool gHttpOk = false;

struct Pend {
  char id[24];
  char cmd[80];
  char output[160];
};
static Pend gPend[kMaxPending];
static int gPendN = 0;

struct Ack {
  char id[24];
  char cmd[80];
  char output[120];
  char error[40];
};
static Ack gAcks[kMaxAcks];
static int gAckN = 0;

struct SmsIn {
  int index;
  char from[24];
  char body[160];
  char reply[140];
  bool sendReply;
};
static SmsIn gInbox[kMaxInbox];
static int gInboxN = 0;
static int gSmsWalk = 0;
static int gSmsStep = 0;
static bool gSmsAgain = false;

static uint32_t gSmsStamps[8];
static uint8_t gSmsStampN = 0;
static uint32_t gLastSmsReply = 0;

// After the TLS drive: context, SSL id, custom request headers, response headers
// so a 3xx Location can be read. Certificate check is seclevel 1 unless lte.tls off.
static const char* kHttpCfg[] = {
    "AT+QHTTPCFG=\"contextid\",1",
    "AT+QHTTPCFG=\"sslctxid\",1",
    "AT+QHTTPCFG=\"requestheader\",1",
    "AT+QHTTPCFG=\"responseheader\",1",
};
static const int kHttpCfgN = 4;

static void resultSet(const char* s) {
  strncpy(gLastResult, s, sizeof(gLastResult) - 1);
  gLastResult[sizeof(gLastResult) - 1] = 0;
}

static bool smsCreds() { return gAllow[0] != 0 && gPass[0] != 0; }

static bool tokenReady() { return gToken[0] != 0 && strstr(gToken, "REPLACE") == nullptr; }

static bool validId(const char* s);
static bool validUrl(const char* u);
static void copyClip(char* dst, size_t cap, const char* src);
static void sanitizeInto(char* dst, size_t cap, const char* src);
static bool containsNoCase(const char* hay, const char* needle);
static void lastSetHead(const char* fmt, ...);
static void lastBegin(const char* kind, const char* head);
static void gpsBodyWrite(const char* extra);
static void noteUserCheckinResult(bool ok);
static bool startBench(BenchKind k);
static bool saveCfg();
static void storeExactFix(const GpsFix& f, bool persist);
static void gpsAutoNote(LocRes res, const char* summary, const char* exactSummary = nullptr);
static void gpsAutoOnDone();
static bool startGpsAuto(GpsRunKind kind);
static void gpsScheduleAfterRun(bool failed);
static bool locSmsMatch(const char* body);
static bool queueLocate(LocReq src, char* err, size_t errCap);
static const char* locResWord(LocRes r);
static void startLocPoll();
static void locPollOnResult(BG77Modem::Status st);
static void gpsApplyAcceptedFix();
static void gpsNoteNoFix();
static bool atAsksPosition(const char* cmd);
static void clearExactOverlay();

static bool configured() {
  if (!tokenReady()) return false;
  if (!validUrl(gUrl) || !validId(gId)) return false;
  if (strstr(gUrl, "worker.example")) return false;
  if (strcmp(gId, "device-id") == 0) return false;
  return true;
}

// One word for `lte status` run= and every busy check. Ignores a stale gBench
// once the phase is Idle. Listening (SMS build) reports checkin so it stays busy.
static const char* busyWord() {
#if defined(LTE_OTA) && LTE_OTA
  if (lteOtaBusy()) return "ota";
#endif
  if (gPhase == Phase::Shutting) return "shutdown";
#if defined(LTE_OTA) && LTE_OTA
  if (gOtaHold && gPhase == Phase::Idle) return "hold";
#endif
  if (gPhase == Phase::Idle) return "-";
  if (gPhase == Phase::Bench || gPhase == Phase::Powering || gBench != BenchKind::None) {
    if (gBench == BenchKind::Test || gBench == BenchKind::TestScan) return "test";
    if (gBench == BenchKind::Gps) return "gps";
    if (gBench == BenchKind::At) return "at";
    if (gPhase == Phase::Bench) return "at";
  }
  return "checkin";
}

static bool lteBusy() { return strcmp(busyWord(), "-") != 0; }

static uint32_t nextBackoffMs() {
  uint32_t cap = gInterval * 1000UL;
  uint32_t b = kBackoffMinMs;
  if (b > cap) b = cap;
  for (uint8_t i = 0; i < gFailCount; i++) {
    if (b >= cap) {
      b = cap;
      break;
    }
    uint32_t n = b * 2UL;
    b = (n < b || n > cap) ? cap : n;
  }
  return b;
}

static void noteAttemptDone(bool ok) {
  noteUserCheckinResult(ok);
  uint32_t now = millis();
  gLastDoneMs = now;
  if (ok) {
    gFailCount = 0;
    gBackoffMs = 0;
    gHaveCheckin = true;
    gLastOkMs = now;
    gNextDue = now + gInterval * 1000UL;
  } else {
    gBackoffMs = nextBackoffMs();
    if (gFailCount < 250) gFailCount++;
    gNextDue = now + gBackoffMs;
  }
}

// Empty is "(none)". Anything else is "set". Never returns the secret.
// The device-token placeholder is handled in replyToken (strstr "REPLACE").
static const char* secretLabel(const char* v) {
  if (!v || !v[0]) return "(none)";
  return "set";
}

static void benchPrint(const char* s) { Serial.println(s); }

static void benchPrintCmd(const char* cmd) {
  Serial.print("> ");
  Serial.println(cmd);
}

static void benchPrintResp(const char* raw) {
  if (!raw) return;
  const char* p = raw;
  int lines = 0;
  int chars = 0;
  while (*p && lines < 24 && chars < 800) {
    char line[200];
    int n = 0;
    while (*p && *p != '\n' && n < (int)sizeof(line) - 1) {
      if (*p != '\r') line[n++] = *p;
      p++;
    }
    if (*p == '\n') p++;
    while (n > 0 && line[n - 1] == ' ') n--;
    line[n] = 0;
    if (n == 0) continue;
    Serial.println(line);
    lines++;
    chars += n;
  }
}

static bool containsNoCase(const char* hay, const char* needle) {
  if (!hay || !needle || !needle[0]) return false;
  size_t n = strlen(needle);
  for (const char* p = hay; *p; p++) {
    size_t i = 0;
    for (; i < n; i++) {
      unsigned char a = (unsigned char)p[i];
      unsigned char b = (unsigned char)needle[i];
      if (!a) return false;
      if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
      if (a != b) break;
    }
    if (i == n) return true;
  }
  return false;
}

// Numeric "+CME ERROR: 504" or the verbose CMEE=2 text for the codes we care about.
static int cmeCode(const char* raw) {
  if (!raw) return -1;
  const char* p = strstr(raw, "+CME ERROR");
  if (p) {
    const char* c = strchr(p, ':');
    if (c) {
      c++;
      while (*c == ' ' || *c == '\t') c++;
      if (*c >= '0' && *c <= '9') return atoi(c);
    }
  }
  if (containsNoCase(raw, "session not active")) return 505;
  if (containsNoCase(raw, "session is ongoing") || containsNoCase(raw, "session ongoing")) return 504;
  if (containsNoCase(raw, "not fixed now") || containsNoCase(raw, "not fixed")) return 516;
  return -1;
}

// True when the numeric code matches, or (no other code) the hint text is present.
static bool cmeIs(const char* raw, int code, const char* hint) {
  int got = cmeCode(raw);
  if (got == code) return true;
  if (got >= 0 && got != code) return false;
  return hint && hint[0] && containsNoCase(raw, hint);
}

static bool simMissingResp(const char* buf) {
  if (!buf) return false;
  if (containsNoCase(buf, "not inserted") || containsNoCase(buf, "sim not inserted")) return true;
  return cmeCode(buf) == 10;
}

static void noteImei(const char* buf) {
  const char* p = buf;
  while (*p) {
    char line[24];
    int n = 0;
    while (*p && *p != '\n' && n < (int)sizeof(line) - 1) {
      if (*p != '\r') line[n++] = *p;
      p++;
    }
    if (*p == '\n') p++;
    line[n] = 0;
    if (n < 14 || n > 17) continue;
    bool digits = true;
    for (int i = 0; i < n; i++) {
      if (line[i] < '0' || line[i] > '9') {
        digits = false;
        break;
      }
    }
    if (digits) {
      copyClip(gImei, sizeof(gImei), line);
      return;
    }
  }
}

static void clearExactOverlay() {
  gExactOverlay = false;
  gExactHead[0] = 0;
  gExactBody[0] = 0;
}

static void storeExactFix(const GpsFix& f, bool persist) {
  if (!gpsCoordValid(f.lat, f.lon)) return;
  gExactLat = f.lat;
  gExactLon = f.lon;
  gExactAlt = f.alt;
  gExactHdop = f.hdop;
  gExactSats = f.sats;
  gExactMs = millis();
  gExactValid = true;
  gExactFresh = true;
  if (persist && !saveCfg()) Serial.println("lte gps: exact fix not saved");
}

static void rememberExactHead(const char* text) {
  sanitizeInto(gExactHead, sizeof(gExactHead), text ? text : "");
  gExactOverlay = gExactHead[0] != 0;
}

// One clock offer. GPS corrects drift > 60 s; network only fills an unset clock.
// A clock set by hand this boot is not fought. The log line has no coordinates.
static void offerClock(CsSource src, uint32_t cand) {
  if (!gClockGet || !gClockSet) return;
  bool manual = gClockManual ? gClockManual() : false;
  uint32_t maxStep = 0;
#ifdef GPS_GUARD
#ifdef GPS_GUARD_TIME_MAX_STEP
  maxStep = GPS_GUARD_TIME_MAX_STEP;
#else
  maxStep = 600;
#endif
#endif
  CsDecision d = csDecide(src, gClockGet(), cand, gClockAuto, manual, maxStep);
  if (d != CS_SET) return;
  gClockSet(cand);
  Serial.println(src == CS_SRC_GPS ? "lte: clock set from GPS" : "lte: clock set from network");
}

void lteCheckinOfferNetTime(const char* resp) {
  uint32_t e = 0;
  if (csParseNet(resp, &e)) offerClock(CS_SRC_NET, e);
}

static bool parseGpsFix(const char* buf) {
  GpsFix f;
  if (!gpsParseQgpsloc(buf, &f)) return false;
  // Time from any 2D/3D fix with the date field, before the auto-location quality gate.
  if (f.nfields >= 10 && f.fix >= 2) {
    uint32_t e = 0;
    if (csParseGps(f.utc, f.date, &e)) offerClock(CS_SRC_GPS, e);
  }
  if (gGpsAuto) {
    if (f.nfields < 11 || !gpsFixQualityOk(f.hdop, f.sats)) {
      gGpsSawPoor = true;
      gGpsPoorHdop = f.hdop;
      gGpsPoorSats = f.sats;
      return false;
    }
    gGpsCurFix = f;
    char line[160];
    snprintf(line, sizeof(line), "lte gps: fix lat=%.5f lon=%.5f hdop=%.1f sats=%d",
             f.lat, f.lon, (double)f.hdop, f.sats);
    Serial.println(line);
    return true;
  }
  // Bench accepts any parseable fix. Mesh head/body stay coarse; serial sees exact.
  storeExactFix(f, true);
  char line[160];
  snprintf(line, sizeof(line), "lte gps: fix lat=%.5f lon=%.5f hdop=%.1f sats=%d",
           f.lat, f.lon, (double)f.hdop, f.sats);
  Serial.println(line);
  double clat = f.lat, clon = f.lon;
  if (!gpsCoarseSnap(f.lat, f.lon, gGpsGridM, &clat, &clon)) {
    clat = 0;
    clon = 0;
  }
  lastSetHead("gps: FIX lat=%.5f lon=%.5f hdop=%.1f sats=%d",
              clat, clon, (double)f.hdop, f.sats);
  char exact[96];
  snprintf(exact, sizeof(exact), "gps: FIX lat=%.5f lon=%.5f hdop=%.1f sats=%d",
           f.lat, f.lon, (double)f.hdop, f.sats);
  rememberExactHead(exact);
  return true;
}

static bool atAsksPosition(const char* cmd) {
  if (!cmd) return false;
  return containsNoCase(cmd, "QGPS") || containsNoCase(cmd, "CGNSS") || containsNoCase(cmd, "GNSS");
}

static bool due(uint32_t when, uint32_t now) {
  if (when == 0) return false;
  return (int32_t)(now - when) >= 0;
}

static void copyClip(char* dst, size_t cap, const char* src) {
  if (!src) src = "";
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = 0;
}

// Printable ASCII. CR is dropped, LF becomes "; ", other controls become a space.
// Runs of spaces collapse. Truncates to cap-1.
static void sanitizeInto(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  if (!src) src = "";
  size_t w = 0;
  bool sp = true;
  while (*src && w + 1 < cap) {
    unsigned char c = (unsigned char)*src++;
    if (c == '\r') continue;
    if (c == '\n') {
      if (sp) continue;
      if (w + 2 >= cap) break;
      dst[w++] = ';';
      dst[w++] = ' ';
      sp = true;
      continue;
    }
    if (c < 32 || c > 126) c = ' ';
    if (c == ' ') {
      if (sp) continue;
      dst[w++] = ' ';
      sp = true;
      continue;
    }
    dst[w++] = (char)c;
    sp = false;
  }
  if (w > 0 && dst[w - 1] == ' ') w--;
  dst[w] = 0;
}

static void lastSetHead(const char* fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  sanitizeInto(gLastHead, sizeof(gLastHead), buf);
  clearExactOverlay();
}

static void lastBegin(const char* kind, const char* head) {
  copyClip(gLastKind, sizeof(gLastKind), kind ? kind : "");
  gLastBody[0] = 0;
  sanitizeInto(gLastHead, sizeof(gLastHead), head ? head : "");
  clearExactOverlay();
}

// Opens one body entry. The separator is written by lastEntryCommit so a
// rejected piece does not leave a trailing " | ".
static char* lastEntryOpen(size_t* cap, size_t* sepAt, size_t* sepLen) {
  size_t cur = strlen(gLastBody);
  size_t seplen = cur ? 3 : 0;
  if (cur + seplen + 1 >= sizeof(gLastBody)) return nullptr;
  *cap = sizeof(gLastBody) - cur - seplen;
  *sepAt = cur;
  *sepLen = seplen;
  return gLastBody + cur + seplen;
}

static void lastEntryCommit(size_t sepAt, size_t sepLen, bool keep) {
  if (!keep) {
    gLastBody[sepAt] = 0;
    return;
  }
  if (sepLen) memcpy(gLastBody + sepAt, " | ", sepLen);
}

static void lastBodyAdd(const char* str) {
  if (!str || !str[0]) return;
  size_t cap = 0, sepAt = 0, sepLen = 0;
  char* slot = lastEntryOpen(&cap, &sepAt, &sepLen);
  if (!slot) return;
  sanitizeInto(slot, cap, str);
  lastEntryCommit(sepAt, sepLen, slot[0] != 0);
}

static bool textHasExactPos(const char* s) {
  if (!s || !s[0]) return false;
  return containsNoCase(s, "+QGPSLOC") || containsNoCase(s, "QGPS") || containsNoCase(s, "lat=") ||
         containsNoCase(s, "lon=") || containsNoCase(s, "GNSS");
}

// Public gps body never keeps a raw +QGPSLOC line or lat=/lon= numbers.
static void gpsBodyWrite(const char* extra) {
  bool pos = textHasExactPos(extra);
  char coarse[160];
  if (pos) copyClip(coarse, sizeof(coarse), "+QGPSLOC: (exact position is serial/LTE only)");
  else copyClip(coarse, sizeof(coarse), extra ? extra : "");
  sanitizeInto(gGpsExtra, sizeof(gGpsExtra), coarse);
  gLastBody[0] = 0;
  char r[24];
  snprintf(r, sizeof(r), "retries=%d", gGpsTries);
  lastBodyAdd(r);
  if (gGpsAlready) lastBodyAdd("already active");
  if (gGpsExtra[0]) lastBodyAdd(gGpsExtra);

  gExactBody[0] = 0;
  if (!pos && !gExactOverlay) return;
  size_t u = 0;
  auto add = [&](const char* piece) {
    if (!piece || !piece[0] || u + 1 >= sizeof(gExactBody)) return;
    if (u) {
      if (u + 4 >= sizeof(gExactBody)) return;
      memcpy(gExactBody + u, " | ", 3);
      u += 3;
      gExactBody[u] = 0;
    }
    size_t room = sizeof(gExactBody) - u;
    sanitizeInto(gExactBody + u, room, piece);
    u += strlen(gExactBody + u);
  };
  add(r);
  if (gGpsAlready) add("already active");
  if (extra && extra[0]) add(extra);
  if (pos) {
    if (!gExactHead[0]) sanitizeInto(gExactHead, sizeof(gExactHead), gLastHead);
    gExactOverlay = true;
  }
}

static bool lineIs(const char* s, size_t n, const char* lit) {
  size_t L = strlen(lit);
  return n == L && memcmp(s, lit, L) == 0;
}

// Copy s into out, collapsing whitespace and dropping non-printable bytes.
static void appendPiece(char* out, size_t cap, size_t* used, const char* s, size_t n) {
  bool sp = false;
  for (size_t i = 0; i < n && *used + 1 < cap; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == '\r') continue;
    if (c < 32 || c > 126) c = ' ';
    if (c == ' ') {
      if (sp || *used == 0) continue;
      out[(*used)++] = ' ';
      out[*used] = 0;
      sp = true;
      continue;
    }
    out[(*used)++] = (char)c;
    out[*used] = 0;
    sp = false;
  }
  if (*used && out[*used - 1] == ' ') out[--(*used)] = 0;
}

// Drop blank lines and the echoed command (lines that start with "AT").
// Drop bare OK unless nothing else remains. Bare ERROR alone becomes "ERROR".
// joinAll false keeps the first useful line; true joins the rest with "; ".
// Writes straight into out up to cap, so a long hex mask is not cut at 160.
static void respSummary(const char* raw, char* out, size_t cap, bool joinAll) {
  if (!out || cap == 0) return;
  out[0] = 0;
  if (!raw) {
    copyClip(out, cap, "ERROR");
    return;
  }
  size_t used = 0;
  bool sawOk = false;
  bool sawErr = false;
  int kept = 0;
  const char* p = raw;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    if (*p == '\n') {
      p++;
      continue;
    }
    const char* content = p;
    while (*p && *p != '\n') p++;
    const char* end = p;
    if (*p == '\n') p++;
    while (end > content && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) end--;
    size_t n = (size_t)(end - content);
    if (n == 0) continue;
    if (n >= 2 && content[0] == 'A' && content[1] == 'T') continue;
    if (lineIs(content, n, "OK")) {
      sawOk = true;
      continue;
    }
    if (lineIs(content, n, "ERROR")) {
      sawErr = true;
      continue;
    }
    if (!joinAll && kept > 0) break;
    if (kept > 0) {
      if (used + 3 >= cap) break;
      out[used++] = ';';
      out[used++] = ' ';
      out[used] = 0;
    }
    size_t before = used;
    appendPiece(out, cap, &used, content, n);
    if (used == before) {
      if (kept > 0 && used >= 2) {
        used -= 2;
        out[used] = 0;
      }
      break;
    }
    kept++;
    if (!joinAll) break;
    if (used + 1 >= cap) break;
  }
  if (out[0]) return;
  if (sawErr) {
    copyClip(out, cap, "ERROR");
    return;
  }
  if (sawOk) copyClip(out, cap, "OK");
}

static void lastMarkAborted() {
  if (gGpsAuto) {
    if (!gGpsFix) gpsAutoNote(LocRes::Aborted, "aborted");
    gUserCheckin = false;
    return;
  }
  char kind[12];
  if (gBench == BenchKind::Gps) copyClip(kind, sizeof(kind), "gps");
  else if (gBench == BenchKind::Test || gBench == BenchKind::TestScan) copyClip(kind, sizeof(kind), "test");
  else if (gBench == BenchKind::At) copyClip(kind, sizeof(kind), "at");
  else if (gGoal == Goal::Checkin || gUserCheckin) copyClip(kind, sizeof(kind), "checkin");
  else if (gLastKind[0]) copyClip(kind, sizeof(kind), gLastKind);
  else copyClip(kind, sizeof(kind), "lte");
  char b[32];
  snprintf(b, sizeof(b), "%s: aborted", kind);
  copyClip(gLastKind, sizeof(gLastKind), kind);
  lastSetHead("%s", b);
  gUserCheckin = false;
}

static void noteUserCheckinResult(bool ok) {
  if (!gUserCheckin) return;
  gUserCheckin = false;
  if (ok) {
    lastBegin("checkin", "checkin: ok");
    return;
  }
  char b[96];
  const char* why = gLastResult[0] ? gLastResult : "fail";
  snprintf(b, sizeof(b), "checkin: FAIL %.48s", why);
  lastBegin("checkin", b);
}

static void trimCopy(char* dst, size_t cap, const char* src) {
  while (*src == ' ') src++;
  copyClip(dst, cap, src);
  size_t n = strlen(dst);
  while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\r')) {
    dst[--n] = 0;
  }
}

// Decimal uint32. Rejects a sign, a leading plus, extra junk, and overflow.
static bool parseU32(const char* s, uint32_t* out) {
  if (!s || *s < '0' || *s > '9') return false;
  uint64_t c = 0;
  size_t n = 0;
  for (; s[n]; n++) {
    if (s[n] < '0' || s[n] > '9') return false;
    if (n >= 10) return false;
    c = c * 10u + (uint64_t)(s[n] - '0');
    if (c > 4294967295ULL) return false;
  }
  if (n == 0) return false;
  *out = (uint32_t)c;
  return true;
}

static bool validId(const char* s) {
  size_t n = strlen(s);
  if (n < 1 || n > 32) return false;
  if (!islower((unsigned char)s[0]) && !isdigit((unsigned char)s[0])) return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (!(islower(c) || isdigit(c) || s[i] == '-')) return false;
  }
  return true;
}

static bool validUrl(const char* u) {
  if (strncmp(u, "https://", 8) != 0) return false;
  if (strlen(u) < 12 || strlen(u) >= sizeof(gUrl)) return false;
  const char* h = u + 8;
  if (*h == 0 || *h == '/') return false;
  for (const char* p = h; *p; p++) {
    if (*p == ' ' || *p == '\r' || *p == '\n' || *p == '"') return false;
    if (*p == '/') return p[1] == 0;
  }
  return true;
}

static void normNumber(char* dst, size_t cap, const char* src) {
  size_t n = 0;
  if (src[0] == '+') {
    if (cap > 1) dst[n++] = '+';
    src++;
  } else if (src[0] == '0' && src[1] == '0') {
    if (cap > 1) dst[n++] = '+';
    src += 2;
  }
  for (; *src && n + 1 < cap; src++) {
    if (*src >= '0' && *src <= '9') dst[n++] = *src;
  }
  dst[n] = 0;
}

static bool numbersMatch(const char* a, const char* b) {
  if (strcmp(a, b) == 0) return true;
  if (a[0] == '+') a++;
  if (b[0] == '+') b++;
  return a[0] && strcmp(a, b) == 0;
}

static bool allowListed(const char* from) {
  char tmp[sizeof(gAllow)];
  copyClip(tmp, sizeof(tmp), gAllow);
  char* save = nullptr;
  for (char* tok = strtok_r(tmp, ",", &save); tok; tok = strtok_r(nullptr, ",", &save)) {
    if (numbersMatch(tok, from)) return true;
  }
  return false;
}

static int battPct(uint16_t mv) {
  float v = mv / 1000.0f;
  if (v >= 4.15f) return 100;
  if (v <= 3.30f) return 0;
  int p = (int)((v - 3.30f) * 100.0f / 0.85f + 0.5f);
  if (p < 0) p = 0;
  if (p > 100) p = 100;
  return p;
}

static bool saveCfg() {
  if (!gFs) return false;
  gFs->remove(kCfgPath);
  File f = gFs->open(kCfgPath, FILE_O_WRITE);
  if (!f) return false;
  const char* mode = "periodic";
  if (gMode == Mode::Off) mode = "off";
  else if (gMode == Mode::Sms) mode = "sms";
  // New keys sit before the OTA block. Old files omit them and still load.
  char buf[1600];
  int n = snprintf(buf, sizeof(buf),
                   "url=%s\nid=%s\ntoken=%s\napn=%s\ninterval=%lu\nminv=%u\nmode=%s\nsms_allow=%s\nsms_pass=%s\n"
                   "sms_key=%s\nsms_ctr=%lu\ntls=%s\nca_len=%lu\nca_xor=%u\n"
                   "gps=%s\ngps_int=%lu\ngps_move=%lu\ngps_mesh=%s\ngps_grid=%lu\nclock_auto=%s\n",
                   gUrl, gId, gToken, gApn, (unsigned long)gInterval, (unsigned)gMinV, mode, gAllow, gPass,
                   gSmsKey, (unsigned long)gSmsCtr, gTlsVerify ? "verify" : "off",
                   (unsigned long)(gCaHave ? gCaLen : 0), (unsigned)(gCaHave ? gCaXor : 0),
                   gGpsOn ? "on" : "off", (unsigned long)gGpsIntHours, (unsigned long)gGpsMoveM,
                   gGpsMesh == GpsMesh::Coarse ? "coarse" : "off", (unsigned long)gGpsGridM,
                   gClockAuto ? "on" : "off");
  if (n < 0 || (size_t)n >= sizeof(buf)) {
    f.close();
    return false;
  }
  if (gExactValid) {
    int m = snprintf(buf + n, sizeof(buf) - (size_t)n, "fix_lat=%.6f\nfix_lon=%.6f\n", gExactLat, gExactLon);
    if (m < 0 || (size_t)m >= sizeof(buf) - (size_t)n) {
      f.close();
      return false;
    }
  }
#if defined(LTE_OTA) && LTE_OTA
  lteOtaCfgAppend(buf, sizeof(buf));
#endif
  f.write((const uint8_t*)buf, strlen(buf));
  f.close();
  return true;
}

static void applyDefaults() {
  copyClip(gUrl, sizeof(gUrl), LTE_DEFAULT_URL);
  copyClip(gId, sizeof(gId), LTE_DEFAULT_ID);
  copyClip(gToken, sizeof(gToken), LTE_DEFAULT_TOKEN);
  copyClip(gApn, sizeof(gApn), LTE_DEFAULT_APN);
  gInterval = LTE_DEFAULT_INTERVAL_SEC;
  if (gInterval < (uint32_t)kMinInterval) gInterval = kMinInterval;
  if (gInterval > (uint32_t)kMaxInterval) gInterval = kMaxInterval;
  gMinV = LTE_MIN_BATT_MV;
  gMode = Mode::Periodic;
  gAllow[0] = 0;
  gPass[0] = 0;
  gSmsKey[0] = 0;
  gSmsCtr = 0;
  gTlsVerify = true;
  gCaLen = 0;
  gCaXor = 0;
  gCaHave = false;
  gGpsOn = true;
  gClockAuto = true;
  gGpsIntHours = 12;
  gGpsMoveM = 200;
  gGpsMesh = GpsMesh::Coarse;
  gGpsGridM = 1000;
  gExactValid = false;
  gExactFresh = false;
  gExactLat = 0;
  gExactLon = 0;
  gExactAlt = 0;
  gExactHdop = 0;
  gExactSats = 0;
  gExactMs = 0;
#if defined(LTE_OTA) && LTE_OTA
  lteOtaApplyDefaults();
#endif
}

static void loadCfg() {
  applyDefaults();
  bool sawFixLat = false;
  bool sawFixLon = false;
  if (!gFs || !gFs->exists(kCfgPath)) return;
  File f = gFs->open(kCfgPath, FILE_O_READ);
  if (!f) return;
  char buf[1600];
  size_t n = 0;
  bool sawCaLen = false;
  bool sawCaXor = false;
  while (f.available() && n + 1 < sizeof(buf)) buf[n++] = (char)f.read();
  f.close();
  buf[n] = 0;
  char* save = nullptr;
  for (char* line = strtok_r(buf, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
    char* eq = strchr(line, '=');
    if (!eq) continue;
    *eq = 0;
    const char* v = eq + 1;
    if (strcmp(line, "url") == 0) copyClip(gUrl, sizeof(gUrl), v);
    else if (strcmp(line, "id") == 0) copyClip(gId, sizeof(gId), v);
    else if (strcmp(line, "token") == 0) copyClip(gToken, sizeof(gToken), v);
    else if (strcmp(line, "apn") == 0) copyClip(gApn, sizeof(gApn), v);
    else if (strcmp(line, "interval") == 0) gInterval = (uint32_t)strtoul(v, nullptr, 10);
    else if (strcmp(line, "minv") == 0) gMinV = (uint16_t)strtoul(v, nullptr, 10);
    else if (strcmp(line, "mode") == 0) {
      if (strcmp(v, "off") == 0) gMode = Mode::Off;
      else if (strcmp(v, "sms") == 0) {
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
        gMode = Mode::Sms;
#else
        gMode = Mode::Periodic;
#endif
      } else gMode = Mode::Periodic;
    } else if (strcmp(line, "sms_allow") == 0) copyClip(gAllow, sizeof(gAllow), v);
    else if (strcmp(line, "sms_pass") == 0) copyClip(gPass, sizeof(gPass), v);
    else if (strcmp(line, "sms_key") == 0) {
      size_t kn = strlen(v);
      if (kn == 0 || (kn >= 16 && kn <= 64)) copyClip(gSmsKey, sizeof(gSmsKey), v);
    } else if (strcmp(line, "sms_ctr") == 0) {
      char* end = nullptr;
      unsigned long c = strtoul(v, &end, 10);
      if (end != v && end && *end == 0) gSmsCtr = (uint32_t)c;
    } else if (strcmp(line, "tls") == 0) {
      // Anything other than off stays verify (fail closed).
      gTlsVerify = (strcmp(v, "off") != 0);
    } else if (strcmp(line, "ca_len") == 0) {
      char* end = nullptr;
      unsigned long c = strtoul(v, &end, 10);
      if (end != v && end && *end == 0) {
        gCaLen = (uint32_t)c;
        sawCaLen = true;
      }
    } else if (strcmp(line, "ca_xor") == 0) {
      char* end = nullptr;
      unsigned long c = strtoul(v, &end, 10);
      if (end != v && end && *end == 0 && c <= 0xFFFFUL) {
        gCaXor = (uint16_t)c;
        sawCaXor = true;
      }
    } else if (strcmp(line, "clock_auto") == 0) {
      if (strcmp(v, "off") == 0) gClockAuto = false;
      else if (strcmp(v, "on") == 0) gClockAuto = true;
    } else if (strcmp(line, "gps") == 0) {
      if (strcmp(v, "off") == 0) gGpsOn = false;
      else if (strcmp(v, "on") == 0) gGpsOn = true;
    } else if (strcmp(line, "gps_int") == 0) {
      unsigned long h = strtoul(v, nullptr, 10);
      if (h <= 168UL) gGpsIntHours = (uint32_t)h;
    } else if (strcmp(line, "gps_move") == 0) {
      unsigned long m = strtoul(v, nullptr, 10);
      if (m >= 10UL && m <= 20000UL) gGpsMoveM = (uint32_t)m;
    } else if (strcmp(line, "gps_mesh") == 0) {
      if (strcmp(v, "off") == 0) gGpsMesh = GpsMesh::Off;
      else if (strcmp(v, "coarse") == 0) gGpsMesh = GpsMesh::Coarse;
    } else if (strcmp(line, "gps_grid") == 0) {
      unsigned long m = strtoul(v, nullptr, 10);
      if (m >= 100UL && m <= 50000UL) gGpsGridM = (uint32_t)m;
    } else if (strcmp(line, "fix_lat") == 0) {
      char* end = nullptr;
      double x = strtod(v, &end);
      if (end != v && end && *end == 0) {
        gExactLat = x;
        sawFixLat = true;
      }
    } else if (strcmp(line, "fix_lon") == 0) {
      char* end = nullptr;
      double x = strtod(v, &end);
      if (end != v && end && *end == 0) {
        gExactLon = x;
        sawFixLon = true;
      }
#if defined(LTE_OTA) && LTE_OTA
    } else {
      lteOtaLoadKey(line, v);
#endif
    }
  }
  if (sawFixLat && sawFixLon && gpsCoordValid(gExactLat, gExactLon)) {
    gExactValid = true;
    gExactFresh = false;
  } else {
    gExactValid = false;
    gExactFresh = false;
  }
  if (gInterval < (uint32_t)kMinInterval) gInterval = kMinInterval;
  if (gInterval > (uint32_t)kMaxInterval) gInterval = kMaxInterval;
  if (gMinV < 3000 || gMinV > 4300) gMinV = LTE_MIN_BATT_MV;
  gCaHave = sawCaLen && sawCaXor && tlsCaMatches(gCaLen, gCaXor);
}

static void savePending() {
  if (!gFs) return;
  gFs->remove(kPendPath);
  if (gPendN <= 0) return;
  File f = gFs->open(kPendPath, FILE_O_WRITE);
  if (!f) return;
  for (int i = 0; i < gPendN; i++) {
    char line[280];
    for (char* p = gPend[i].output; *p; p++) {
      if (*p == '\t' || *p == '\r' || *p == '\n') *p = ' ';
    }
    snprintf(line, sizeof(line), "%s\t%s\t%s\n", gPend[i].id, gPend[i].cmd, gPend[i].output);
    f.write((const uint8_t*)line, strlen(line));
  }
  f.close();
}

static void loadPending() {
  gPendN = 0;
  if (!gFs || !gFs->exists(kPendPath)) return;
  File f = gFs->open(kPendPath, FILE_O_READ);
  if (!f) return;
  char buf[700];
  size_t n = 0;
  while (f.available() && n + 1 < sizeof(buf)) buf[n++] = (char)f.read();
  f.close();
  buf[n] = 0;
  char* save = nullptr;
  for (char* line = strtok_r(buf, "\n", &save); line && gPendN < kMaxPending; line = strtok_r(nullptr, "\n", &save)) {
    char* t1 = strchr(line, '\t');
    if (!t1) continue;
    *t1 = 0;
    char* t2 = strchr(t1 + 1, '\t');
    if (!t2) continue;
    *t2 = 0;
    copyClip(gPend[gPendN].id, sizeof(gPend[gPendN].id), line);
    copyClip(gPend[gPendN].cmd, sizeof(gPend[gPendN].cmd), t1 + 1);
    copyClip(gPend[gPendN].output, sizeof(gPend[gPendN].output), t2 + 1);
    gPendN++;
  }
}

static void dropPending(int index) {
  if (index < 0 || index >= gPendN) return;
  for (int i = index; i + 1 < gPendN; i++) gPend[i] = gPend[i + 1];
  gPendN--;
  savePending();
}

static bool issue(const char* cmd, uint32_t timeoutMs) {
  if (!gModem.startAt(cmd, timeoutMs)) return false;
  gAwait = true;
  return true;
}

static void hostFromUrl(const char* url) {
  gHost[0] = 0;
  if (!url || strncmp(url, "https://", 8) != 0) return;
  copyClip(gHost, sizeof(gHost), url + 8);
  char* sl = strchr(gHost, '/');
  if (sl) *sl = 0;
}

static void copySess() {
  copyClip(gSessUrl, sizeof(gSessUrl), gUrl);
  size_t n = strlen(gSessUrl);
  if (n > 9 && gSessUrl[n - 1] == '/') gSessUrl[n - 1] = 0;
  copyClip(gSessId, sizeof(gSessId), gId);
  copyClip(gSessToken, sizeof(gSessToken), gToken);
  copyClip(gSessApn, sizeof(gSessApn), gApn);
  hostFromUrl(gSessUrl);
}

static void beginShutdown() {
  gPhase = Phase::Shutting;
  gShutT0 = millis();
  gAwait = false;
  gModem.setGnssBias(false);
  gModem.enableRiWake(false);
  gModem.requestShutdown();
}

static void failSession(const char* why) {
  if (gPhase == Phase::Shutting) return;
  Serial.print("lte fail: ");
  Serial.println(why);
  resultSet(why);
  if (gGoal == Goal::Checkin) {
    noteAttemptDone(false);
    if (gGpsWaitBoot) {
      gGpsWaitBoot = false;
      gGpsNextMs = millis();
    }
  }
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
  if (gMode == Mode::Sms && !gSuppressed && smsCreds()) gNextListen = millis() + kListenRetryMs;
#endif
  gGoal = Goal::None;
  beginShutdown();
}

#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
static void enterListening() {
  gGoal = Goal::None;
  gPhase = Phase::Listening;
  gAwait = false;
  if (BG77Modem::riPinConfigured()) {
    gModem.enableRiWake(true);
    // UART off so the nRF HFCLK can stop. RI (GUESS, P0.24) wakes System ON sleep.
    gModem.pinsQuiet();
  } else {
    gModem.enableRiWake(false);
  }
  Serial.println("lte: listening (edrx)");
}
#endif

static void startPower(Goal goal) {
  copySess();
  gGoal = goal;
  gSessionT0 = millis();
  gCsq = 99;
  gHaveRf = false;
  gReg = -1;
  gOp[0] = 0;
  gIp[0] = 0;
  gModemFw[0] = 0;
  gStep = 0;
  gAtTries = 0;
  gAwait = false;
  Serial.println(goal == Goal::Checkin ? "lte: check-in power on" : "lte: sms listen power on");
  if (!gModem.startPowerOn()) {
    failSession("power on rejected");
    return;
  }
  gPhase = Phase::Powering;
}

static bool appendEsc(char* dst, size_t cap, size_t* used, const char* src) {
  size_t n = *used;
  for (; *src; src++) {
    char c = *src;
    if (c == '"' || c == '\\') {
      if (n + 2 >= cap) return false;
      dst[n++] = '\\';
      dst[n++] = c;
    } else if (c == '\n' || c == '\r' || c == '\t') {
      if (n + 1 >= cap) return false;
      dst[n++] = ' ';
    } else {
      if (n + 1 >= cap) return false;
      dst[n++] = c;
    }
  }
  dst[n] = 0;
  *used = n;
  return true;
}

static bool jbAdd(char* dst, size_t cap, size_t* used, const char* chunk) {
  size_t n = strlen(chunk);
  if (*used + n >= cap) return false;
  memcpy(dst + *used, chunk, n + 1);
  *used += n;
  return true;
}

static bool appendFwFields(char* dst, size_t cap, size_t* u) {
  if (!jbAdd(dst, cap, u, FIRMWARE_NAME)) return false;
  if (!jbAdd(dst, cap, u, "\",\"ver\":\"")) return false;
  if (!jbAdd(dst, cap, u, FORK_VERSION)) return false;
  char num[64];
  snprintf(num, sizeof(num), "\",\"seq\":%lu,\"build\":\"", (unsigned long)FW_OTA_SEQ);
  if (!jbAdd(dst, cap, u, num)) return false;
  return jbAdd(dst, cap, u, FORK_BUILD_ID);
}

static bool buildStatusJson() {
  size_t u = 0;
  gJson[0] = 0;
  char num[24];
  if (!jbAdd(gJson, sizeof(gJson), &u, "{\"type\":\"status\",\"fw\":\"")) return false;
  if (!appendFwFields(gJson, sizeof(gJson), &u)) return false;
  snprintf(num, sizeof(num), "\",\"uptime\":%lu,\"wake\":%d", (unsigned long)(millis() / 1000UL), gWakeCode);
  if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  if (gIdleMv > 0) {
    snprintf(num, sizeof(num), ",\"battery_v\":%u.%02u,\"battery_pct\":%d",
             (unsigned)(gIdleMv / 1000), (unsigned)((gIdleMv % 1000) / 10), battPct(gIdleMv));
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  if (gLoadMv > 0) {
    snprintf(num, sizeof(num), ",\"battery_load_v\":%u.%02u",
             (unsigned)(gLoadMv / 1000), (unsigned)((gLoadMv % 1000) / 10));
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  snprintf(num, sizeof(num), ",\"csq\":%d", gCsq);
  if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  if (gHaveRf) {
    snprintf(num, sizeof(num), ",\"rsrp\":%d,\"rsrq\":%d", gRsrp, gRsrq);
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  if (gOp[0]) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"operator\":\"")) return false;
    if (!appendEsc(gJson, sizeof(gJson), &u, gOp)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
  }
  if (gReg >= 0) {
    snprintf(num, sizeof(num), ",\"reg\":%d", gReg);
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  if (gIp[0]) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"ip\":\"")) return false;
    if (!appendEsc(gJson, sizeof(gJson), &u, gIp)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
  }
  if (gModemFw[0]) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"modem_fw\":\"")) return false;
    if (!appendEsc(gJson, sizeof(gJson), &u, gModemFw)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
  }
  if (!jbAdd(gJson, sizeof(gJson), &u, ",\"msg\":\"")) return false;
  char msg[180];
  snprintf(msg, sizeof(msg), "meshcore %s %s", gMeshVer, gLastResult[0] ? gLastResult : "boot");
  if (!appendEsc(gJson, sizeof(gJson), &u, msg)) return false;
  if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
  {
    char loc[120];
    double lat = 0, lon = 0;
    if (gExactValid && gpsCoordValid(gExactLat, gExactLon)) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"loc_src\":\"gps\"")) return false;
      snprintf(loc, sizeof(loc), ",\"lat\":%.6f,\"lon\":%.6f", gExactLat, gExactLon);
      if (!jbAdd(gJson, sizeof(gJson), &u, loc)) return false;
      if (gExactFresh) {
        snprintf(loc, sizeof(loc), ",\"loc_hdop\":%.1f,\"loc_sats\":%d,\"loc_age_s\":%lu",
                 (double)gExactHdop, gExactSats,
                 (unsigned long)((millis() - gExactMs) / 1000UL));
        if (!jbAdd(gJson, sizeof(gJson), &u, loc)) return false;
      }
    } else if (gGetStored && gGetStored(&lat, &lon) && gpsCoordValid(lat, lon)) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"loc_src\":\"manual\"")) return false;
      snprintf(loc, sizeof(loc), ",\"lat\":%.6f,\"lon\":%.6f", lat, lon);
      if (!jbAdd(gJson, sizeof(gJson), &u, loc)) return false;
    } else {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"loc_src\":\"none\"")) return false;
    }
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"loc_mesh\":\"")) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, gGpsMesh == GpsMesh::Coarse ? "coarse" : "off")) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
    const char* res = locResWord(gLocRes);
    if (res) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"loc_res\":\"")) return false;
      if (!jbAdd(gJson, sizeof(gJson), &u, res)) return false;
      if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
    }
    if (gLocReqJson == LocReq::Server) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"loc_req\":\"server\"")) return false;
      gLocReqJson = LocReq::None;
    } else if (gLocReqJson == LocReq::Sms) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"loc_req\":\"sms\"")) return false;
      gLocReqJson = LocReq::None;
    }
  }
  if (!jbAdd(gJson, sizeof(gJson), &u, "}")) return false;
  return true;
}

static bool buildCmdJson(const char* id, const char* cmd, const char* output, const char* error) {
  size_t u = 0;
  gJson[0] = 0;
  if (!jbAdd(gJson, sizeof(gJson), &u, "{\"type\":\"cmd\",\"fw\":\"")) return false;
  if (!appendFwFields(gJson, sizeof(gJson), &u)) return false;
  if (!jbAdd(gJson, sizeof(gJson), &u, "\",\"cmd_id\":\"")) return false;
  if (!appendEsc(gJson, sizeof(gJson), &u, id)) return false;
  if (!jbAdd(gJson, sizeof(gJson), &u, "\",\"cmd\":\"")) return false;
  if (!appendEsc(gJson, sizeof(gJson), &u, cmd)) return false;
  if (!jbAdd(gJson, sizeof(gJson), &u, "\",\"output\":\"")) return false;
  if (!appendEsc(gJson, sizeof(gJson), &u, output ? output : "")) return false;
  if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
  if (error && error[0]) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"error\":\"")) return false;
    if (!appendEsc(gJson, sizeof(gJson), &u, error)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
  }
  return jbAdd(gJson, sizeof(gJson), &u, "}");
}

static bool buildHttp(const char* verbPath, bool isGet) {
  // Caller fills gJson for POST. This must not rebuild it.
  const char* body = isGet ? "" : gJson;
  int blen = (int)strlen(body);
  int n;
  if (isGet) {
    n = snprintf(gHttp, sizeof(gHttp),
                 "GET %s HTTP/1.1\r\n"
                 "Host: %s\r\n"
                 "X-Device-Key: %s\r\n"
                 "User-Agent: MeshCore-RAK-LTE/" FORK_VERSION "\r\n"
                 "Connection: close\r\n"
                 "\r\n",
                 verbPath, gHost, gSessToken);
  } else {
    n = snprintf(gHttp, sizeof(gHttp),
                 "POST %s HTTP/1.1\r\n"
                 "Host: %s\r\n"
                 "Content-Type: application/json\r\n"
                 "X-Device-Key: %s\r\n"
                 "Content-Length: %d\r\n"
                 "Connection: close\r\n"
                 "User-Agent: MeshCore-RAK-LTE/" FORK_VERSION "\r\n"
                 "\r\n"
                 "%s",
                 verbPath, gHost, gSessToken, blen, body);
  }
  if (n <= 0 || n >= (int)sizeof(gHttp)) return false;
  gHttpLen = (uint16_t)n;
  return true;
}

static void addAck(const char* id, const char* cmd, const char* output, const char* error) {
  if (gAckN >= kMaxAcks) return;
  Ack& a = gAcks[gAckN++];
  copyClip(a.id, sizeof(a.id), id);
  copyClip(a.cmd, sizeof(a.cmd), cmd);
  copyClip(a.output, sizeof(a.output), output ? output : "");
  copyClip(a.error, sizeof(a.error), error ? error : "");
}

static bool eqLower(const char* s, const char* lit) {
  for (; *lit; s++, lit++) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c != *lit) return false;
  }
  return *s == 0;
}

static bool prefixLower(const char* s, const char* lit, const char** rest) {
  for (; *lit; s++, lit++) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c != *lit) return false;
  }
  if (rest) *rest = s;
  return true;
}

static void queueCli(const char* id, const char* text) {
  if (eqLower(text, "reboot") || eqLower(text, "poweroff") || eqLower(text, "shutdown")) {
    addAck(id, text, "rebooting", nullptr);
    if (eqLower(text, "reboot")) gReboot = true;
    else gPowerOff = true;
    return;
  }
  if (gPendN >= kMaxPending) {
    addAck(id, text, "", "deferred overflow");
    return;
  }
  char reply[160];
  reply[0] = 0;
  char cmd[100];
  copyClip(cmd, sizeof(cmd), text);
  // Sender is NULL on this path. The flag makes handleCommand treat it as remote.
  gWorkerCli = true;
  if (gExec) gExec(cmd, reply);
  gWorkerCli = false;
  Pend& p = gPend[gPendN++];
  copyClip(p.id, sizeof(p.id), id);
  copyClip(p.cmd, sizeof(p.cmd), text);
  copyClip(p.output, sizeof(p.output), reply);
  savePending();
}

static void handleWorkerCmd(const char* id, const char* command) {
  char cmd[120];
  trimCopy(cmd, sizeof(cmd), command);
  const char* rest = nullptr;
  if (eqLower(cmd, "reboot")) {
    addAck(id, "reboot", "rebooting", nullptr);
    gReboot = true;
  } else if (eqLower(cmd, "poweroff") || eqLower(cmd, "shutdown")) {
    addAck(id, cmd, "powering off", nullptr);
    gPowerOff = true;
  } else if (prefixLower(cmd, "checkin_interval", &rest)) {
    while (*rest == ' ') rest++;
    long sec = strtol(rest, nullptr, 10);
    if (*rest == 0 || sec < kMinInterval || sec > kMaxInterval) {
      addAck(id, cmd, "", "bad interval");
    } else {
      gInterval = (uint32_t)sec;
      saveCfg();
      char out[32];
      snprintf(out, sizeof(out), "OK %ld", sec);
      addAck(id, "checkin_interval", out, nullptr);
    }
  } else if (eqLower(cmd, "locate") || eqLower(cmd, "gps") || eqLower(cmd, "loc")) {
    char err[24];
    err[0] = 0;
    if (!queueLocate(LocReq::Server, err, sizeof(err))) addAck(id, cmd, "", err);
    else addAck(id, "locate", "locate queued", nullptr);
  } else if (prefixLower(cmd, "cli ", &rest) || prefixLower(cmd, "cli\t", &rest)) {
    while (*rest == ' ') rest++;
    if (*rest == 0) addAck(id, "cli", "", "empty");
    else queueCli(id, rest);
  } else {
    addAck(id, cmd, "", "ignored");
  }
}

static void parseCommandBody(const char* buf) {
  gAckN = 0;
  const char* p = buf;
  while (*p) {
    char line[160];
    int n = 0;
    while (*p && *p != '\n' && n < (int)sizeof(line) - 1) {
      if (*p != '\r') line[n++] = *p;
      p++;
    }
    if (*p == '\n') p++;
    line[n] = 0;
    if (line[0] == 0 || line[0] == '+' || line[0] == '{' || strncmp(line, "OK", 2) == 0) continue;
    if (strncmp(line, "CONNECT", 7) == 0 || strncmp(line, "HTTP/", 5) == 0) continue;
    char* tab = strchr(line, '\t');
    if (!tab) continue;
    *tab = 0;
    if (gAckN >= kMaxAcks) break;
    handleWorkerCmd(line, tab + 1);
  }
}

static int ceregStat(const char* buf) {
  const char* p = strstr(buf, "+CEREG:");
  if (!p) return -1;
  p += 7;
  int a = 0, b = 0;
  if (sscanf(p, " %d,%d", &a, &b) == 2) return b;
  if (sscanf(p, " %d", &a) == 1) return a;
  return -1;
}

static void noteSignal(const char* buf) {
  const char* p = strstr(buf, "+CSQ:");
  if (p) {
    int a = 99, b = 99;
    if (sscanf(p, "+CSQ: %d,%d", &a, &b) == 2) gCsq = a;
  }
  p = strstr(buf, "+QCSQ:");
  if (p) {
    const char* c = strchr(p, ',');
    int rssi = 0, rsrp = 0, sinr = 0, rsrq = 0;
    if (c && sscanf(c, ",%d,%d,%d,%d", &rssi, &rsrp, &sinr, &rsrq) == 4) {
      gRsrp = rsrp;
      gRsrq = rsrq;
      gHaveRf = true;
    }
  }
  p = strstr(buf, "+COPS:");
  if (p) {
    const char* q1 = strchr(p, '"');
    if (q1) {
      q1++;
      const char* q2 = strchr(q1, '"');
      if (q2 && (size_t)(q2 - q1) < sizeof(gOp)) {
        memcpy(gOp, q1, (size_t)(q2 - q1));
        gOp[q2 - q1] = 0;
      }
    }
  }
  p = strstr(buf, "+CGPADDR:");
  if (p) {
    const char* q1 = strchr(p, '"');
    if (q1) {
      q1++;
      const char* q2 = strchr(q1, '"');
      if (q2 && (size_t)(q2 - q1) < sizeof(gIp)) {
        memcpy(gIp, q1, (size_t)(q2 - q1));
        gIp[q2 - q1] = 0;
      }
    } else {
      int ctx = 0;
      char ip[48];
      if (sscanf(p, "+CGPADDR: %d,%47s", &ctx, ip) == 2) copyClip(gIp, sizeof(gIp), ip);
    }
  }
}

static void noteModemFw(const char* buf) {
  const char* p = buf;
  while (*p) {
    char line[48];
    int n = 0;
    while (*p && *p != '\n' && n < (int)sizeof(line) - 1) {
      if (*p != '\r') line[n++] = *p;
      p++;
    }
    if (*p == '\n') p++;
    line[n] = 0;
    if (n == 0 || strcmp(line, "OK") == 0 || line[0] == '+' || line[0] == 'A') continue;
    copyClip(gModemFw, sizeof(gModemFw), line);
    return;
  }
}

static int nthQuote(const char* s, int which, char* dst, size_t cap) {
  int n = 0;
  const char* p = s;
  while (*p) {
    if (*p == '"') {
      p++;
      const char* e = strchr(p, '"');
      if (!e) return -1;
      if (n == which) {
        size_t L = (size_t)(e - p);
        if (L >= cap) L = cap - 1;
        memcpy(dst, p, L);
        dst[L] = 0;
        return 0;
      }
      n++;
      p = e + 1;
    } else {
      p++;
    }
  }
  return -1;
}

#if LTE_SMS_ANY
static int parseCmgl(const char* buf) {
  gInboxN = 0;
  const char* p = buf;
  while (*p && gInboxN < kMaxInbox) {
    const char* hit = strstr(p, "+CMGL:");
    if (!hit) break;
    const char* nl = strchr(hit, '\n');
    char hdr[120];
    if (!nl) break;
    size_t hl = (size_t)(nl - hit);
    if (hl >= sizeof(hdr)) hl = sizeof(hdr) - 1;
    memcpy(hdr, hit, hl);
    hdr[hl] = 0;
    SmsIn& m = gInbox[gInboxN];
    memset(&m, 0, sizeof(m));
    m.index = atoi(hit + 6);
    char rawFrom[32];
    rawFrom[0] = 0;
    nthQuote(hdr, 1, rawFrom, sizeof(rawFrom));
    normNumber(m.from, sizeof(m.from), rawFrom);
    const char* b = nl + 1;
    const char* next = strstr(b, "+CMGL:");
    const char* end = next ? next : b + strlen(b);
    size_t bn = 0;
    for (const char* c = b; c < end && bn + 1 < sizeof(m.body); c++) {
      if (*c == '\r') continue;
      if (*c == '\n') {
        if (bn == 0) continue;
        if (strncmp(c + 1, "OK", 2) == 0) break;
        m.body[bn++] = ' ';
      } else {
        m.body[bn++] = *c;
      }
    }
    while (bn > 0 && m.body[bn - 1] == ' ') bn--;
    m.body[bn] = 0;
    // Drop a trailing OK token if it was glued on.
    if (bn >= 2 && strcmp(m.body + bn - 2, "OK") == 0 && (bn == 2 || m.body[bn - 3] == ' ')) {
      bn = (bn == 2) ? 0 : bn - 3;
      while (bn > 0 && m.body[bn - 1] == ' ') bn--;
      m.body[bn] = 0;
    }
    p = end;
    if (m.index > 0) gInboxN++;
  }
  return gInboxN;
}
#endif

// "rak <counter> <cmd> <mac>". A body that starts this way never falls through
// to the passphrase verb, even when the MAC is wrong.
static bool looksRak(const char* body) {
  if (!body) return false;
  char a = body[0];
  char b = body[1];
  char c = body[2];
  if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
  if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
  if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  if (a != 'r' || b != 'a' || c != 'k') return false;
  return body[3] == ' ' || body[3] == '\t';
}

static void smsNote(const char* line) {
  if (!line || !line[0]) return;
  Serial.print("lte ");
  Serial.println(line);
  if (gLastHead[0]) lastBodyAdd(line);
  else lastBegin("sms", line);
}

static const char* smsErrWord(SmsAuthErr e) {
  switch (e) {
    case SMS_AUTH_LONG: return "long";
    case SMS_AUTH_CMD: return "cmd";
    case SMS_AUTH_MAC: return "mac";
    case SMS_AUTH_REPLAY: return "replay";
    case SMS_AUTH_OVERFLOW: return "overflow";
    case SMS_AUTH_KEY: return "key";
    default: return "format";
  }
}

static void acceptSmsCmd(const SmsAuthResult& r) {
  // Persist the counter only after a valid MAC and an allowed command.
  gSmsCtr = r.counter;
  char line[40];
  snprintf(line, sizeof(line), "sms: %.20s", r.cmd_text);
  smsNote(line);
  switch (r.cmd) {
    case SMS_CMD_UPDATE_CHECK:
#if defined(LTE_OTA) && LTE_OTA
      if (gSmsUpd != 2) gSmsUpd = 1;
#endif
      break;
    case SMS_CMD_UPDATE_START:
#if defined(LTE_OTA) && LTE_OTA
      gSmsUpd = 2;
#endif
      break;
    case SMS_CMD_CHECKIN:
      gForceCheckin = true;
      gSmsWake = true;
      break;
    case SMS_CMD_LOC: {
      char err[24];
      err[0] = 0;
      queueLocate(LocReq::Sms, err, sizeof(err));
      break;
    }
    case SMS_CMD_AUTO_ON:
#if defined(LTE_OTA) && LTE_OTA
      lteOtaSetAuto(true);
#endif
      break;
    case SMS_CMD_AUTO_OFF:
#if defined(LTE_OTA) && LTE_OTA
      lteOtaSetAuto(false);
#endif
      break;
    default:
      break;
  }
  if (!saveCfg()) Serial.println("lte sms: counter not saved");
}

static void handleInboxBody(const char* body) {
  if (looksRak(body)) {
    SmsAuthResult r;
    smsAuthCheck(body, gSmsKey, strlen(gSmsKey), gSmsCtr, &r);
    if (r.err == SMS_AUTH_OK) acceptSmsCmd(r);
    else {
      char line[32];
      snprintf(line, sizeof(line), "sms: ignored %s", smsErrWord(r.err));
      smsNote(line);
    }
    return;
  }
  if (locSmsMatch(body)) {
    Serial.println("lte sms: loc");
    char err[24];
    err[0] = 0;
    queueLocate(LocReq::Sms, err, sizeof(err));
  }
}

#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
static bool smsReplyAllowed(uint32_t now) {
  if (gLastSmsReply && (uint32_t)(now - gLastSmsReply) < kSmsGapMs) return false;
  int c = 0;
  for (int i = 0; i < 8; i++) {
    if (gSmsStamps[i] && (uint32_t)(now - gSmsStamps[i]) < kSmsHourMs) c++;
  }
  return c < kSmsPerHour;
}

static void noteSmsReply(uint32_t now) {
  gLastSmsReply = now;
  gSmsStamps[gSmsStampN++ & 7] = now;
}

static void prepareSms(SmsIn& m) {
  m.sendReply = false;
  m.reply[0] = 0;
  if (looksRak(m.body)) {
    handleInboxBody(m.body);
    return;
  }
  if (locSmsMatch(m.body)) {
    Serial.println("lte sms: loc");
    char err[24];
    err[0] = 0;
    queueLocate(LocReq::Sms, err, sizeof(err));
    return;
  }
  if (!smsCreds() || !allowListed(m.from)) {
    Serial.println("lte sms: rejected");
    return;
  }
  const char* cmd = nullptr;
  size_t pn = strlen(gPass);
  if (strncmp(m.body, gPass, pn) != 0 || m.body[pn] != ' ') {
    Serial.println("lte sms: rejected");
    return;
  }
  cmd = m.body + pn + 1;
  while (*cmd == ' ') cmd++;
  char verb[48];
  trimCopy(verb, sizeof(verb), cmd);
  // Log the verb only. Never log the passphrase or the raw body.
  Serial.print("lte sms: ");
  Serial.println(verb);
  if (eqLower(verb, "reboot")) {
    gReboot = true;
    if (smsReplyAllowed(millis())) {
      copyClip(m.reply, sizeof(m.reply), "rebooting");
      m.sendReply = true;
    }
  } else if (eqLower(verb, "status")) {
    char rep[16] = "unk";
    if (gExec) {
      char cbuf[20];
      char rbuf[40];
      copyClip(cbuf, sizeof(cbuf), "get repeat");
      rbuf[0] = 0;
      gExec(cbuf, rbuf);
      if (strstr(rbuf, "off")) copyClip(rep, sizeof(rep), "off");
      else if (strstr(rbuf, "on")) copyClip(rep, sizeof(rep), "on");
    }
    if (smsReplyAllowed(millis())) {
      uint16_t mv = gLastMv;
      snprintf(m.reply, sizeof(m.reply), "bat=%u.%02u up=%lu fw=%s rep=%s csq=%d",
               (unsigned)(mv / 1000), (unsigned)((mv % 1000) / 10),
               (unsigned long)(millis() / 1000UL), kFw, rep, gCsq);
      m.sendReply = true;
    } else {
      Serial.println("lte sms: reply rate-limited");
    }
  } else if (eqLower(verb, "checkin")) {
    if (!tokenReady()) {
      if (smsReplyAllowed(millis())) {
        copyClip(m.reply, sizeof(m.reply), "no token");
        m.sendReply = true;
      }
    } else {
      gForceCheckin = true;
      gSmsWake = true;
      if (smsReplyAllowed(millis())) {
        copyClip(m.reply, sizeof(m.reply), "checkin queued");
        m.sendReply = true;
      }
    }
  } else if (eqLower(verb, "start update")) {
#if defined(LTE_OTA) && LTE_OTA
    Serial.println("lte: use lte update start");
    if (smsReplyAllowed(millis())) {
      copyClip(m.reply, sizeof(m.reply), "use lte update start");
      m.sendReply = true;
    }
#else
    Serial.println("lte: start update not implemented");
    if (smsReplyAllowed(millis())) {
      copyClip(m.reply, sizeof(m.reply), "not implemented");
      m.sendReply = true;
    }
#endif
  } else if (eqLower(verb, "repeat off") || eqLower(verb, "repeat on")) {
    if (gExec) {
      char cbuf[24];
      char rbuf[80];
      snprintf(cbuf, sizeof(cbuf), "set %s", verb);
      rbuf[0] = 0;
      gExec(cbuf, rbuf);
      if (smsReplyAllowed(millis())) {
        copyClip(m.reply, sizeof(m.reply), rbuf[0] ? rbuf : "OK");
        m.sendReply = true;
      }
    }
  } else if (smsReplyAllowed(millis())) {
    copyClip(m.reply, sizeof(m.reply), "unknown");
    m.sendReply = true;
  }
  if (m.sendReply) noteSmsReply(millis());
}
#endif

// SMS update wins over auto for this session. Auto runs only after a successful
// check-in, and only when the inbox did not ask for an update. No extra wake.
static bool maybeOtaAfter(bool checkinOk) {
  if (gReboot || gPowerOff) return false;
#if defined(LTE_OTA) && LTE_OTA
  if (gSmsUpd) {
    int kind = (gSmsUpd == 2) ? 4 : 3;
    gSmsUpd = 0;
    if (lteOtaBegin(kind)) return true;
    return false;
  }
  if (checkinOk && lteOtaAutoDue(millis())) {
    lteOtaAutoStamp(millis());
    if (lteOtaBegin(5)) return true;
  }
#else
  (void)checkinOk;
  gSmsUpd = 0;
#endif
  return false;
}

static void endAfterPoll(bool checkinOk) {
  gLocPoll = LocPoll::None;
  if (!maybeOtaAfter(checkinOk)) beginShutdown();
}

static void finishCheckin(bool ok) {
  gBootWake = false;
  if (gGpsWaitBoot) {
    gGpsWaitBoot = false;
    gGpsNextMs = millis();
  }
  resultSet(ok ? "ok" : gLastResult);
  noteAttemptDone(ok);
  Serial.println(ok ? "lte: check-in done" : "lte: check-in finished with error");
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
  // Inbox was already read in the listen session. OTA (if any) before eDRX.
  if (!(gReboot || gPowerOff || gMode != Mode::Sms || gSuppressed || !smsCreds())) {
    if (maybeOtaAfter(ok)) return;
    gGoal = Goal::Listen;
    gPhase = Phase::ListenCfg;
    gStep = 0;
    gAtTries = 0;
    gAwait = false;
    return;
  }
#endif
  if (ok && (gPass[0] || gSmsKey[0]) && !gReboot && !gPowerOff) {
    startLocPoll();
    return;
  }
  if (maybeOtaAfter(ok)) return;
  gGoal = Goal::None;
  beginShutdown();
}

static mesh::MainBoard* gBoard = nullptr;

static bool prepHttp() {
  char path[80];
  bool isGet = false;
  if (gHttpPhase == 0 && gHttpIndex >= gPendN) {
    gHttpPhase = 1;
    gHttpIndex = 0;
  }
  if (gHttpPhase == 0) {
    Pend& p = gPend[gHttpIndex];
    if (!buildCmdJson(p.id, p.cmd, p.output, nullptr)) return false;
    snprintf(path, sizeof(path), "/ingest/%s", gSessId);
  } else if (gHttpPhase == 1) {
    gLoadMv = gLastMv;
    if (gBoard) {
      uint16_t mv = gBoard->getBattMilliVolts();
      if (mv) gLoadMv = mv;
    }
    if (!buildStatusJson()) return false;
    snprintf(path, sizeof(path), "/ingest/%s", gSessId);
  } else if (gHttpPhase == 2) {
    isGet = true;
    snprintf(path, sizeof(path), "/api/dev/%s/commands", gSessId);
  } else if (gHttpPhase == 3) {
    if (gHttpIndex >= gAckN) {
      gHttpPhase = 4;
      return true;
    }
    Ack& a = gAcks[gHttpIndex];
    if (!buildCmdJson(a.id, a.cmd, a.output, a.error[0] ? a.error : nullptr)) return false;
    snprintf(path, sizeof(path), "/ingest/%s", gSessId);
  } else {
    return true;
  }
  const char* verbPath = path;
  if (!gUseAbs) {
    gHops = 0;
    hostFromUrl(gSessUrl);
    int un = snprintf(gActiveUrl, sizeof(gActiveUrl), "%s%s", gSessUrl, path);
    if (un <= 0 || un >= (int)sizeof(gActiveUrl)) {
      failSession("Err - redirect url too long");
      return false;
    }
  } else {
    // Path can be ~1.4 KB. gCap is free until the next QHTTPREAD capture.
    if (!httpSplitHttps(gActiveUrl, gHost, sizeof(gHost), (char*)gCap, sizeof(gCap))) {
      failSession("url");
      return false;
    }
    verbPath = (const char*)gCap;
  }
  if (!buildHttp(verbPath, isGet)) {
    failSession("Err - redirect url too long");
    return false;
  }
  char at[48];
  snprintf(at, sizeof(at), "AT+QHTTPURL=%u,80", (unsigned)strlen(gActiveUrl));
  gHsub = HSub::UrlWait;
  return issue(at, 20000);
}

static void advanceHttpJob(bool ok) {
  if (gHttpPhase == 0) {
    if (ok) dropPending(gHttpIndex);
    else gHttpIndex++;
  } else if (gHttpPhase == 1) {
    gHttpOk = ok;
    if (!ok) resultSet("status post failed");
    gHttpPhase = 2;
  } else if (gHttpPhase == 2) {
    gHttpPhase = 3;
    gHttpIndex = 0;
    if (!ok) gAckN = 0;
  } else if (gHttpPhase == 3) {
    gHttpIndex++;
  }
  gHsub = HSub::Prep;
  gAwait = false;
  gUseAbs = false;
  gHops = 0;
}

static bool isHttpRedirect(int code) {
  return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

static void httpOnResult(BG77Modem::Status st) {
  if (gHsub == HSub::UrlWait) {
    if (st != BG77Modem::Status::Connect) {
      if (st == BG77Modem::Status::Error && strlen(gActiveUrl) > 255) {
        failSession("Err - redirect url too long");
        return;
      }
      Serial.println("lte http: url connect failed");
      advanceHttpJob(false);
      return;
    }
    gWaitUntil = millis() + 30; // short pause after CONNECT before the payload
    gHsub = HSub::UrlPause;
    gAwait = false;
    return;
  }
  if (gHsub == HSub::UrlWrite) {
    if (st != BG77Modem::Status::Ok) {
      advanceHttpJob(false);
      return;
    }
    char at[48];
    if (gHttpPhase == 2) {
      // GUESS: QHTTPGET custom-header form is timeout first, then header length.
      snprintf(at, sizeof(at), "AT+QHTTPGET=80,%u", (unsigned)gHttpLen);
    } else {
      snprintf(at, sizeof(at), "AT+QHTTPPOST=%u,80,80", (unsigned)gHttpLen);
    }
    gHsub = HSub::VerbWait;
    issue(at, 90000);
    return;
  }
  if (gHsub == HSub::VerbWait) {
    if (st != BG77Modem::Status::Connect) {
      advanceHttpJob(false);
      return;
    }
    gWaitUntil = millis() + 30;
    gHsub = HSub::VerbPause;
    gAwait = false;
    return;
  }
  if (gHsub == HSub::VerbWrite) {
    int err = -1, code = 0;
    const char* key = (gHttpPhase == 2) ? "+QHTTPGET:" : "+QHTTPPOST:";
    const char* p = strstr(gModem.response(), key);
    bool parsed = p && sscanf(strchr(p, ':') ? strchr(p, ':') + 1 : p, " %d,%d", &err, &code) == 2;
    if (st != BG77Modem::Status::Urc || !parsed || err != 0) {
      Serial.println("lte http: bad status");
      advanceHttpJob(false);
      return;
    }
    if (isHttpRedirect(code)) {
      gRedirCode = code;
      memset(gCap, 0, sizeof(gCap));
      if (!gModem.startCapture("AT+QHTTPREAD=80", gCap, (uint16_t)(sizeof(gCap) - 1), 30000)) {
        failSession("redirect");
        return;
      }
      gAwait = true;
      gHsub = HSub::RedirWait;
      return;
    }
    if (code != 200) {
      Serial.println("lte http: bad status");
      advanceHttpJob(false);
      return;
    }
    gHsub = HSub::ReadWait;
    issue("AT+QHTTPREAD=80", 30000);
    return;
  }
  if (gHsub == HSub::RedirWait) {
    if (st != BG77Modem::Status::Ok) {
      failSession("redirect");
      return;
    }
    HttpParsed* hp = httpParsedScratch();
    HttpDecision* dec = httpDecisionScratch();
    const char* body = (const char*)gCap;
    httpParseResponse(body, strlen(body), hp);
    int status = hp->saw_status ? hp->status : gRedirCode;
    httpDecideRedirect(status, hp->location, hp->has_location, gActiveUrl, gHops, dec);
    if (dec->act != HTTP_ACT_FOLLOW) {
      failSession(dec->err ? dec->err : "redirect");
      return;
    }
    copyClip(gActiveUrl, sizeof(gActiveUrl), dec->next);
    gHops++;
    gUseAbs = true;
    gHsub = HSub::Prep;
    gAwait = false;
    return;
  }
  if (gHsub == HSub::ReadWait) {
    if (st != BG77Modem::Status::Connect) {
      advanceHttpJob(false);
      return;
    }
    gModem.armData(30000, "+QHTTPREAD:");
    gAwait = true;
    gHsub = HSub::ReadArm;
    return;
  }
  if (gHsub == HSub::ReadArm) {
    if (st == BG77Modem::Status::Urc && gHttpPhase == 2) parseCommandBody(gModem.response());
    advanceHttpJob(st == BG77Modem::Status::Urc || st == BG77Modem::Status::Ok);
  }
}

static void startBringupStep() {
  const uint32_t t = 8000;
  switch (gStep) {
    case 0: issue("AT", 2000); break;
    case 1: issue("ATE0", 3000); break;
    case 2: issue("AT+CFUN=1", 15000); break;
    case 3: issue("AT+CPIN?", 5000); break;
    case 4: issue("AT+QCFG=\"nwscanseq\",0203,1", t); break;
    case 5: issue("AT+QCFG=\"iotopmode\",0,1", t); break;
    case 6: issue("AT+CPSMS=0", t); break;
    default: issue("AT+CEREG?", 5000); break;
  }
}

static void onBringup(BG77Modem::Status st) {
  bool optional = (gStep == 4 || gStep == 5 || gStep == 6);
  if (gStep == 0 && st != BG77Modem::Status::Ok) {
    if (++gAtTries < 12) {
      gWaitUntil = millis() + 500;
      return;
    }
    failSession("no AT");
    return;
  }
  if (gStep == 3) {
    if (simMissingResp(gModem.response())) {
      failSession("sim missing");
      return;
    }
    if (st != BG77Modem::Status::Ok || !strstr(gModem.response(), "READY")) {
      failSession("sim not ready");
      return;
    }
  } else if (gStep == 7) {
    if (st == BG77Modem::Status::Ok) {
      int reg = ceregStat(gModem.response());
      gReg = reg;
      if (reg == 1 || reg == 5) {
        if (gGoal == Goal::Checkin) {
          gPhase = Phase::Checkin;
          gStep = 0;
          gAtTries = 0;
        } else {
          gPhase = Phase::ListenCfg;
          gStep = 0;
          gAtTries = 0;
        }
        return;
      }
      if (reg == 3) {
        failSession("registration denied");
        return;
      }
    }
    uint32_t cap = (gGoal == Goal::Checkin) ? kSessionMs : kListenBringupMs;
    if ((uint32_t)(millis() - gSessionT0) > cap - 15000UL) {
      failSession("no registration");
      return;
    }
    gWaitUntil = millis() + 2000;
    return;
  } else if (st != BG77Modem::Status::Ok && !optional) {
    if (gStep == 1) {
      // echo-off is best-effort
    } else {
      failSession("bringup at");
      return;
    }
  }
  gStep++;
  gAtTries = 0;
}

static TlsRes tlsResOf(BG77Modem::Status st) {
  if (st == BG77Modem::Status::Ok) return TLS_RES_OK;
  if (st == BG77Modem::Status::Connect) return TLS_RES_CONNECT;
  return TLS_RES_ERR;
}

static void enterHttpPhase() {
  gPhase = Phase::Http;
  gHttpPhase = 0;
  gHttpIndex = 0;
  gHttpOk = false;
  gAckN = 0;
  gHsub = HSub::Prep;
  gAwait = false;
  gHops = 0;
  gUseAbs = false;
  gTlsSaw = false;
}

// Step 100 is the TLS drive (clock, CA file, seclevel). Step 101 is QHTTPCFG.
// A bad clock or any SSL error fails the session before the first HTTPS request.
static void startCheckinStep() {
  if (gStep == 100) {
    if (!gTlsSaw) {
      bool match = gCaHave && tlsCaMatches(gCaLen, gCaXor);
      tlsDriveInit(&gTls, gTlsVerify, match);
      gTlsSaw = true;
    }
    if (!tlsDriveNext(&gTls)) {
      if (gTls.failed) {
        failSession(gTls.err[0] ? gTls.err : "tls: sslcfg");
        return;
      }
      gStep = 101;
      gCfgStep = 0;
      if (!issue(kHttpCfg[0], 8000)) failSession("httpcfg");
      return;
    }
    if (gTls.send == TLS_SEND_PEM) {
      const char* pem = tlsCaPem();
      size_t n = tlsCaLen();
      if (!pem || !n || !gModem.startRaw((const uint8_t*)pem, n, 30000, nullptr)) {
        failSession("tls: cacert");
        return;
      }
      gAwait = true;
      return;
    }
    if (!gTls.cmd[0] || !issue(gTls.cmd, 8000)) failSession("tls: sslcfg");
    return;
  }
  if (gStep == 101) {
    if (gCfgStep < 0 || gCfgStep >= kHttpCfgN) {
      enterHttpPhase();
      return;
    }
    if (!issue(kHttpCfg[gCfgStep], 8000)) failSession("httpcfg");
    return;
  }
  if (gStep == 0) issue("AT+CEDRXS=0", 5000);
  else if (gStep == 1) issue("AT+CSQ", 5000);
  else if (gStep == 2) issue("AT+QCSQ", 5000);
  else if (gStep == 3) issue("AT+COPS?", 8000);
  else if (gStep == 4) issue("AT+CGMR", 5000);
  else if (gStep == 5) {
    snprintf(gCmd, sizeof(gCmd), "AT+QICSGP=1,1,\"%s\",\"\",\"\",0", gSessApn);
    issue(gCmd, 8000);
  } else if (gStep == 6) issue("AT+QIACT=1", 60000);
  else if (gStep == 7) issue("AT+CGPADDR=1", 8000);
}

static void onCheckin(BG77Modem::Status st) {
  if (gStep == 100) {
    if (st == BG77Modem::Status::Ok) lteCheckinOfferNetTime(gModem.response());
    if (!tlsDriveResult(&gTls, tlsResOf(st), gModem.response())) {
      failSession(gTls.err[0] ? gTls.err : "tls: sslcfg");
      return;
    }
    if (gTls.did_upload) {
      gCaLen = (uint32_t)tlsCaLen();
      gCaXor = tlsCaXor();
      gCaHave = true;
      gTls.did_upload = false;
      if (!saveCfg()) Serial.println("lte tls: ca note not saved");
    }
    if (gTls.wait_ms > 0) {
      gWaitUntil = millis() + (uint32_t)gTls.wait_ms;
      gTls.wait_ms = 0;
    }
    return;
  }
  if (gStep == 101) {
    if (st != BG77Modem::Status::Ok) {
      failSession("httpcfg");
      return;
    }
    gCfgStep++;
    if (gCfgStep >= kHttpCfgN) enterHttpPhase();
    return;
  }
  if (gStep == 1 || gStep == 2 || gStep == 3) noteSignal(gModem.response());
  if (gStep == 4 && st == BG77Modem::Status::Ok) noteModemFw(gModem.response());
  if (gStep == 7) {
    noteSignal(gModem.response());
    if (gIp[0] == 0) {
      failSession("no ip");
      return;
    }
  }
  bool requiredFail = (st != BG77Modem::Status::Ok);
  // eDRX off, signal, COPS, CGMR, and an already-active QIACT are optional.
  // TLS (step 100) and QHTTPCFG (step 101) are not: those return above.
  bool optional = (gStep == 0 || gStep == 2 || gStep == 3 || gStep == 4 || gStep == 6);
  if (gStep == 5 && requiredFail) {
    failSession("qicsgp");
    return;
  }
  if (requiredFail && !optional && gStep != 5 && gStep != 7) {
    failSession("checkin at");
    return;
  }
  if (gStep == 1 && st != BG77Modem::Status::Ok) gCsq = 99;
  gStep++;
  if (gStep == 8) {
    gStep = 100;
    gTlsSaw = false;
  }
}

#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
static void startListenStep() {
  if (gStep == 0) issue("AT+CMGF=1", 5000);
  else if (gStep == 1) issue(kCnmi, 5000);
  else if (gStep == 2) issue("AT+CPSMS=0", 5000);
  else if (gStep == 3) issue(kEdrx, 8000);
  else issue("AT+CEDRXS?", 5000);
}

static void beginSmsFetch() {
  gPhase = Phase::Sms;
  gSmsStep = 0;
  gSmsWalk = 0;
  gInboxN = 0;
  gAwait = false;
  if (!gModem.uartIsOn()) gModem.uartBegin();
  gModem.enableRiWake(false);
}

static void onListenCfg(BG77Modem::Status st) {
  (void)st;
  if (gStep == 4) {
    const char* r = gModem.response();
    if (strstr(r, "+CEDRX")) {
      Serial.print("lte edrx: ");
      // One short line, no secrets.
      char line[80];
      copyClip(line, sizeof(line), strstr(r, "+CEDRX"));
      char* nl = strchr(line, '\n');
      if (nl) *nl = 0;
      Serial.println(line);
    }
    beginSmsFetch();
    return;
  }
  gStep++;
}

static void onSms(BG77Modem::Status st) {
  if (gSmsStep == 0) {
    // CMGL just finished (or is about to be sent — caller issues it).
    if (st == BG77Modem::Status::Ok || st == BG77Modem::Status::Error || st == BG77Modem::Status::Timeout) {
      parseCmgl(gModem.response());
      gSmsWalk = 0;
      gSmsAgain = (gInboxN >= kMaxInbox);
      if (gInboxN == 0) {
        if (gGoal == Goal::Checkin) {
          gPhase = Phase::Checkin;
          gStep = 0;
        } else {
          enterListening();
        }
        return;
      }
      prepareSms(gInbox[0]);
      gSmsStep = 1;
      return;
    }
  }
  if (gSmsStep == 1) {
    snprintf(gCmd, sizeof(gCmd), "AT+CMGD=%d", gInbox[gSmsWalk].index);
    gSmsStep = 2;
    issue(gCmd, 8000);
    return;
  }
  if (gSmsStep == 2) {
    SmsIn& m = gInbox[gSmsWalk];
    if (m.sendReply && m.reply[0]) {
      // Strip anything that would end the SMS early.
      for (char* c = m.reply; *c; c++) {
        if (*c == 0x1A || *c == '\r') *c = ' ';
      }
      snprintf(gCmd, sizeof(gCmd), "AT+CMGS=\"%s\"", m.from);
      gSmsStep = 3;
      issue(gCmd, 15000);
      return;
    }
    gSmsStep = 5;
  }
  if (gSmsStep == 3) {
    if (st != BG77Modem::Status::Prompt) {
      Serial.println("lte sms: send failed");
      gSmsStep = 5;
    } else {
      char body[150];
      size_t n = strlen(gInbox[gSmsWalk].reply);
      if (n > 140) n = 140;
      memcpy(body, gInbox[gSmsWalk].reply, n);
      body[n++] = 0x1A;
      gModem.startRaw((const uint8_t*)body, n, 60000, nullptr);
      gAwait = true;
      gSmsStep = 4;
      return;
    }
  }
  if (gSmsStep == 4) {
    gSmsStep = 5;
  }
  if (gSmsStep == 5) {
    gSmsWalk++;
    if (gSmsWalk < gInboxN) {
      prepareSms(gInbox[gSmsWalk]);
      gSmsStep = 1;
      return;
    }
    if (gSmsAgain) {
      gSmsStep = 0;
      gAwait = false;
      return;
    }
    if (gReboot || gPowerOff) {
      beginShutdown();
      return;
    }
    if (gForceCheckin && gPhase != Phase::Shutting) {
      gForceCheckin = false;
      gWakeCode = gSmsWake ? 2 : 0;
      gSmsWake = false;
      gGoal = Goal::Checkin;
      gSessionT0 = millis();
      gIdleMv = gLastMv;
      if (gReg == 1 || gReg == 5) {
        gPhase = Phase::Checkin;
        gStep = 0;
        gAwait = false;
      } else {
        startPower(Goal::Checkin);
      }
      return;
    }
    if (gGoal == Goal::Checkin) {
      gPhase = Phase::Checkin;
      gStep = 0;
      gAwait = false;
      return;
    }
#if defined(LTE_OTA) && LTE_OTA
    // Listen-only: an authenticated update uses the modem that is already up.
    // Auto-update does not run here.
    if (gSmsUpd) {
      int kind = (gSmsUpd == 2) ? 4 : 3;
      gSmsUpd = 0;
      if (lteOtaBegin(kind)) return;
    }
#endif
    enterListening();
  }
}
#endif

static void sampleBatt(mesh::MainBoard& board, uint32_t now) {
  if (gLastVsample && (uint32_t)(now - gLastVsample) < 30000UL) return;
  gLastVsample = now;
  uint16_t mv = board.getBattMilliVolts();
  if (mv == 0) return;
  gLastMv = mv;
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
  if (gMode == Mode::Sms && !gSuppressed && mv < gMinV &&
      (gPhase == Phase::Listening || gPhase == Phase::Idle)) {
    Serial.println("lte: low battery, sms -> periodic");
    gSuppressed = true;
    if (gPhase == Phase::Listening) beginShutdown();
  } else if (gSuppressed && mv >= gMinV) {
    Serial.println("lte: battery recovered, sms listen");
    gSuppressed = false;
    gNextListen = now;
  }
#endif
}

static void idleTick(uint32_t now) {
  if (gForceCheckin) {
    gForceCheckin = false;
    gNextDue = now;
  }
  bool battBad = (gLastMv > 0 && gLastMv < gMinV);
  if (gUserCheckin && gMode == Mode::Off) {
    gUserCheckin = false;
    lastBegin("checkin", "checkin: FAIL mode off");
  }
  if (gMode != Mode::Off && due(gNextDue, now)) {
    if (!configured()) {
      if (gUserCheckin) {
        gUserCheckin = false;
        lastBegin("checkin", "checkin: FAIL not configured");
      }
      if (!gLoggedCfg) {
        Serial.println("lte: not configured (set lte.url/id/token); modem stays off");
        gLoggedCfg = true;
      }
      gNextDue = now + gInterval * 1000UL;
    } else if (battBad) {
      if (gUserCheckin) {
        gUserCheckin = false;
        lastBegin("checkin", "checkin: FAIL low battery");
      }
      Serial.println("lte: low battery, check-in skipped");
      gNextDue = now + kLowRetryMs;
    } else {
      gWakeCode = 0;
      if (gBootWake) gWakeCode = 1;
      if (gSmsWake) gWakeCode = 2;
      if (gLocateWake) gWakeCode = 3;
      gSmsWake = false;
      gLocateWake = false;
      gBootWake = false;
      gIdleMv = gLastMv ? gLastMv : 0;
      gLoggedToken = false;
      gLoggedCfg = false;
      startPower(Goal::Checkin);
      return;
    }
  }
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
  bool wantSms = (gMode == Mode::Sms && !gSuppressed && smsCreds() && !battBad);
  if (gMode == Mode::Sms && !gSuppressed && !smsCreds() && !gLoggedSmsOff) {
    // Stored mode stays sms. Holding eDRX with commands disabled would burn ~16 mAh/day.
    Serial.println("lte: sms commands disabled (empty allowlist or passphrase); modem stays off");
    gLoggedSmsOff = true;
  }
  if (smsCreds()) gLoggedSmsOff = false;
  if (wantSms && (gNextListen == 0 || due(gNextListen, now)) && gPhase == Phase::Idle) {
    gNextListen = 0;
    startPower(Goal::Listen);
    return;
  }
#else
  (void)battBad;
#endif
  // GPS after check-in-due so a due check-in wins. idleTick is Idle-only.
  if (gReboot || gPowerOff) return;
  if (lteBusy()) return;
  if (gLocReq != LocReq::None) {
    if (battBad) {
      gpsAutoNote(LocRes::Lowbatt, "skipped low battery");
      gLocReq = LocReq::None;
      return;
    }
    startGpsAuto(GpsRunKind::Locate);
    return;
  }
  bool waitBootCheckin = gGpsWaitBoot && configured() && gMode != Mode::Off;
  if (waitBootCheckin) return;
  if (!gGpsOn) return;
  if (gGpsNextMs == 0 || !due(gGpsNextMs, now)) return;
  if (battBad) {
    gpsAutoNote(LocRes::Lowbatt, "skipped low battery");
    gGpsNextMs = now + kLowRetryMs;
    return;
  }
  startGpsAuto(gGpsSchedKind);
}

static const char* locResWord(LocRes r) {
  switch (r) {
    case LocRes::Ok: return "ok";
    case LocRes::Moved: return "moved";
    case LocRes::Unchanged: return "unchanged";
    case LocRes::Nofix: return "nofix";
    case LocRes::Poor: return "poor";
    case LocRes::Lowbatt: return "lowbatt";
    case LocRes::Modem: return "modem";
    case LocRes::Off: return "off";
    case LocRes::Aborted: return "aborted";
    default: return nullptr;
  }
}

static bool locSmsMatch(const char* body) { return gpsLocSmsMatch(gPass, body); }

static bool locRateLimited(uint32_t now) {
  if (gLocEndedMs == 0) return false;
  return (int32_t)(now - gLocEndedMs) < 300000;
}

static bool queueLocate(LocReq src, char* err, size_t errCap) {
  uint32_t now = millis();
  if (gLastMv > 0 && gLastMv < gMinV) {
    if (err) copyClip(err, errCap, "low battery");
    return false;
  }
  if (locRateLimited(now)) {
    if (err) copyClip(err, errCap, "rate limit");
    return false;
  }
  gLocReq = src;
  return true;
}

static void gpsAutoNote(LocRes res, const char* summary, const char* exactSummary) {
  gLocRes = res;
  sanitizeInto(gGpsAutoSummary, sizeof(gGpsAutoSummary), summary ? summary : "");
  const char* ex = (exactSummary && exactSummary[0]) ? exactSummary : (summary ? summary : "");
  sanitizeInto(gExactSummary, sizeof(gExactSummary), ex);
  lastBegin("gps", gGpsAutoSummary[0] ? gGpsAutoSummary : "gpsloc");
  if (gExactSummary[0] && strcmp(gExactSummary, gGpsAutoSummary) != 0) {
    sanitizeInto(gExactHead, sizeof(gExactHead), gExactSummary);
    gExactBody[0] = 0;
    gExactOverlay = true;
  }
}

static void gpsApplyAcceptedFix() {
  const GpsFix& f = gGpsCurFix;
  bool haveExact = gExactValid && gpsCoordValid(gExactLat, gExactLon);
  double dist = 0;
  GpsApplyKind ak = (gGpsRunKind == GpsRunKind::Boot) ? GPS_APPLY_BOOT : GPS_APPLY_PERIODIC;
  bool should = gpsShouldApply(ak, haveExact, gExactLat, gExactLon, f.lat, f.lon, gGpsMoveM, &dist);
  if (!haveExact) dist = 0;
  unsigned moved = (dist < 0) ? 0 : (unsigned)(dist + 0.5);
  bool valid = gpsCoordValid(f.lat, f.lon);
  if (should && valid) storeExactFix(f, true);

  double clat = 0, clon = 0;
  bool snapped = valid && gpsCoarseSnap(f.lat, f.lon, gGpsGridM, &clat, &clon);
  bool applied = false;
  if (should && valid && snapped && gGpsOn && gGpsMesh == GpsMesh::Coarse && gApplyLoc) {
    double slat = 0, slon = 0;
    bool haveNode = gGetStored && gGetStored(&slat, &slon);
    bool same = haveNode && gpsCoarseSame(clat, slat) && gpsCoarseSame(clon, slon);
    if (!same) applied = gApplyLoc(clat, clon);
  }

  char coarse[96];
  char exact[96];
  LocRes res = LocRes::Unchanged;
  if (applied) {
    snprintf(coarse, sizeof(coarse), "gpsloc: UPDATED lat=%.5f lon=%.5f moved=%um hdop=%.1f sats=%d",
             clat, clon, moved, (double)f.hdop, f.sats);
    snprintf(exact, sizeof(exact), "gpsloc: UPDATED lat=%.5f lon=%.5f moved=%um hdop=%.1f sats=%d",
             f.lat, f.lon, moved, (double)f.hdop, f.sats);
    res = (ak == GPS_APPLY_BOOT || !haveExact) ? LocRes::Ok : LocRes::Moved;
  } else if (!gGpsOn) {
    snprintf(coarse, sizeof(coarse), "unchanged moved=%um", moved);
    if (should && valid) {
      snprintf(exact, sizeof(exact), "gpsloc: UPDATED lat=%.5f lon=%.5f moved=%um hdop=%.1f sats=%d",
               f.lat, f.lon, moved, (double)f.hdop, f.sats);
    } else {
      snprintf(exact, sizeof(exact), "unchanged moved=%um", moved);
    }
    res = LocRes::Off;
  } else if (gGpsMesh == GpsMesh::Off && should && valid) {
    snprintf(coarse, sizeof(coarse), "gpsloc: stored mesh=off moved=%um hdop=%.1f sats=%d",
             moved, (double)f.hdop, f.sats);
    snprintf(exact, sizeof(exact), "gpsloc: UPDATED lat=%.5f lon=%.5f moved=%um hdop=%.1f sats=%d",
             f.lat, f.lon, moved, (double)f.hdop, f.sats);
    res = (ak == GPS_APPLY_BOOT || !haveExact) ? LocRes::Ok : LocRes::Moved;
  } else if (should && valid) {
    snprintf(coarse, sizeof(coarse), "unchanged moved=%um", moved);
    snprintf(exact, sizeof(exact), "gpsloc: cell same lat=%.5f lon=%.5f moved=%um hdop=%.1f sats=%d",
             f.lat, f.lon, moved, (double)f.hdop, f.sats);
    res = LocRes::Unchanged;
  } else {
    snprintf(coarse, sizeof(coarse), "unchanged moved=%um", moved);
    snprintf(exact, sizeof(exact), "unchanged moved=%um", moved);
    res = LocRes::Unchanged;
  }
  gpsAutoNote(res, coarse, exact);
}

static void gpsScheduleAfterRun(bool failed) {
  uint32_t now = millis();
  if (gGpsRunKind == GpsRunKind::Locate) gLocEndedMs = now;
  if (failed) {
    if (gGpsRetryLeft > 0) {
      gGpsRetryLeft--;
      gGpsNextMs = now + 3600000UL;
      gGpsSchedKind = (gGpsRunKind == GpsRunKind::Boot) ? GpsRunKind::Boot : GpsRunKind::Periodic;
      return;
    }
  } else {
    gGpsRetryLeft = 3;
  }
  uint32_t iv = gpsIntervalMs(gGpsIntHours);
  if (!gGpsOn || iv == 0) {
    gGpsNextMs = 0;
    return;
  }
  gGpsSchedKind = GpsRunKind::Periodic;
  gGpsNextMs = now + iv;
}

static void gpsAutoOnDone() {
  if (!gGpsAuto) return;
  bool failed = (gLocRes == LocRes::Nofix || gLocRes == LocRes::Poor || gLocRes == LocRes::Modem ||
                 gLocRes == LocRes::Aborted);
  bool wasLocate = (gGpsRunKind == GpsRunKind::Locate);
  LocReq req = gLocReq;
  if (wasLocate) gLocReq = LocReq::None;
  gpsScheduleAfterRun(failed);
  gGpsAuto = false;
  bool battBad = (gLastMv > 0 && gLastMv < gMinV);
  if (wasLocate && req != LocReq::None && !battBad && !gReboot && !gPowerOff) {
    gForceCheckin = true;
    gLocateWake = true;
    gLocReqJson = req;
  }
}

static bool startGpsAuto(GpsRunKind kind) {
  gGpsAuto = true;
  gGpsRunKind = kind;
  gGpsTimeoutMs = (kind == GpsRunKind::Periodic) ? 120000UL : 300000UL;
  gGpsSawPoor = false;
  gGpsPoorHdop = 0;
  gGpsPoorSats = 0;
  memset(&gGpsCurFix, 0, sizeof(gGpsCurFix));
  if (!startBench(BenchKind::Gps)) {
    gpsAutoNote(LocRes::Modem, "modem fail");
    gpsAutoOnDone();
    return false;
  }
  return true;
}

static void gpsNoteNoFix() {
  uint32_t sec = gGpsTimeoutMs / 1000UL;
  if (gGpsSawPoor) {
    char sum[96];
    snprintf(sum, sizeof(sum), "poor fix hdop=%.1f sats=%d", (double)gGpsPoorHdop, gGpsPoorSats);
    gpsAutoNote(LocRes::Poor, sum);
  } else {
    char sum[48];
    snprintf(sum, sizeof(sum), "no fix after %lus", (unsigned long)sec);
    gpsAutoNote(LocRes::Nofix, sum);
  }
}

static void startLocPoll() {
  gLocPoll = LocPoll::Cmgf;
  gLocDelIdx = 0;
  gInboxN = 0;
  gAwait = false;
  gGoal = Goal::None;
  gPhase = Phase::Sms;
}

static void locPollOnResult(BG77Modem::Status st) {
  if (gLocPoll == LocPoll::Cmgf) {
    if (st == BG77Modem::Status::Timeout || st == BG77Modem::Status::Error) {
      endAfterPoll(true);
      return;
    }
    gLocPoll = LocPoll::Cscs;
    return;
  }
  if (gLocPoll == LocPoll::Cscs) {
    gLocPoll = LocPoll::Cmgl;
    return;
  }
  if (gLocPoll == LocPoll::Cmgl) {
    if (st == BG77Modem::Status::Timeout) {
      endAfterPoll(true);
      return;
    }
    parseCmgl(gModem.response());
    for (int i = 0; i < gInboxN; i++) handleInboxBody(gInbox[i].body);
    gLocDelIdx = 0;
    if (gInboxN <= 0) {
      endAfterPoll(true);
      return;
    }
    gLocPoll = LocPoll::Del;
    return;
  }
  if (gLocPoll == LocPoll::Del) {
    gLocDelIdx++;
    if (gLocDelIdx >= gInboxN) endAfterPoll(true);
  }
}

static const char* kTestAt[] = {
    "AT",
    "ATI",
    "AT+QGMR",
    "AT+GSN",
    "AT+CPIN?",
    "AT+CSQ",
    "AT+QCSQ",
    "AT+QCFG=\"iotopmode\"",
    "AT+QCFG=\"band\"",
    "AT+QCFG=\"nwscanseq\"",
    "AT+CFUN?",
};
static const uint16_t kTestTo[] = {
    3000, 5000, 5000, 5000, 5000, 5000, 5000, 8000, 8000, 8000, 5000,
};
static const int kTestN = 11;

static const char* testCmdAt(int step) {
  if (gBench == BenchKind::TestScan && step == kTestN) return "AT+COPS=?";
  if (step >= 0 && step < kTestN) return kTestAt[step];
  return nullptr;
}

static uint32_t testCmdTo(int step) {
  if (gBench == BenchKind::TestScan && step == kTestN) return 180000;
  if (step >= 0 && step < kTestN) return kTestTo[step];
  return 8000;
}

static int testCmdCount() {
  return (gBench == BenchKind::TestScan) ? (kTestN + 1) : kTestN;
}

static bool startBench(BenchKind k) {
  gBench = k;
  gBenchStep = 0;
  gBenchTries = 0;
  gAtPass = false;
  gCpinMissing = false;
  gImei[0] = 0;
  gModemFw[0] = 0;
  gGpsFix = false;
  gGpsTries = 0;
  gGpsAlready = false;
  gGpsProgMs = 0;
  gGpsDeadline = 0;
  gGpsErr[0] = 0;
  gGpsExtra[0] = 0;
  if (k != BenchKind::Gps) gGpsAuto = false;
  else if (!gGpsAuto) gGpsTimeoutMs = 300000UL;
  gForcedOff = false;
  gAborting = false;
  gAwait = false;
  gGoal = Goal::None;
  gWaitUntil = 0;
  gSessionT0 = millis();
  if (k == BenchKind::Test || k == BenchKind::TestScan) lastBegin("test", "test: running");
  else if (k == BenchKind::Gps) lastBegin("gps", "gps: running");
  if (k != BenchKind::Gps) gModem.setGnssBias(false);
  if (gModem.isReady()) {
    gPhase = Phase::Bench;
    if (gModem.gotRdy()) benchPrint("lte: RDY");
    return true;
  }
  if (!gModem.isOff()) {
    gBench = BenchKind::None;
    return false;
  }
  benchPrint(k == BenchKind::Gps ? "lte gps: power on" :
             k == BenchKind::At ? "lte at: power on" : "lte test: power on");
  if (!gModem.startPowerOn()) {
    gBench = BenchKind::None;
    return false;
  }
  gPhase = Phase::Powering;
  return true;
}

static void benchSend(const char* cmd, uint32_t timeoutMs) {
  benchPrintCmd(cmd);
  if (!issue(cmd, timeoutMs)) {
    benchPrint("lte: AT send failed");
    gModem.setGnssBias(false);
    beginShutdown();
  }
}

static void rememberAt(const char* cmd) {
  char tmp[44];
  size_t n = 0;
  if (!cmd) cmd = "";
  while (*cmd == ' ') cmd++;
  while (cmd[n] && n < 40) {
    tmp[n] = cmd[n];
    n++;
  }
  tmp[n] = 0;
  sanitizeInto(gAtShown, sizeof(gAtShown), tmp);
}

static const char* testStepLabel(int step) {
  switch (step) {
    case 0: return "AT";
    case 1: return "ATI";
    case 2: return "FW(QGMR)";
    case 3: return "IMEI(GSN)";
    case 4: return "CPIN";
    case 5: return "CSQ";
    case 6: return "QCSQ";
    case 7: return "IOT(iotopmode)";
    case 8: return "BAND";
    case 9: return "SCANSEQ";
    case 10: return "CFUN";
    default: return "COPS";
  }
}

static void recordTestStep(int step) {
  size_t cap = 0, sepAt = 0, sepLen = 0;
  char* slot = lastEntryOpen(&cap, &sepAt, &sepLen);
  if (slot) {
    const char* lab = (step == 4 && gCpinMissing) ? "CPIN" : testStepLabel(step);
    int pn = snprintf(slot, cap, "%s=", lab);
    if (pn < 0 || (size_t)pn >= cap) pn = (int)cap > 0 ? (int)cap - 1 : 0;
    slot[pn] = 0;
    respSummary(gModem.response(), slot + pn, cap - (size_t)pn, false);
    if (!slot[pn]) copyClip(slot + pn, cap - (size_t)pn, "OK");
    if (step == 4 && gCpinMissing) {
      size_t L = strlen(slot);
      const char* tag = " (no SIM)";
      if (L + strlen(tag) < cap) memcpy(slot + L, tag, strlen(tag) + 1);
    }
    lastEntryCommit(sepAt, sepLen, slot[0] != 0);
  }
  lastSetHead("test: running %d/%d", step + 1, testCmdCount());
}

static void atNoteWaiting(const char* cmd) {
  rememberAt(cmd);
  copyClip(gLastKind, sizeof(gLastKind), "at");
  gLastBody[0] = 0;
  if (atAsksPosition(cmd)) {
    lastSetHead("at: (position is serial/LTE only) (waiting)");
    char eh[96];
    snprintf(eh, sizeof(eh), "at: %.40s (waiting)", gAtShown[0] ? gAtShown : "AT");
    sanitizeInto(gExactHead, sizeof(gExactHead), eh);
    gExactBody[0] = 0;
    gExactOverlay = true;
    return;
  }
  lastSetHead("at: %.40s (waiting)", gAtShown[0] ? gAtShown : "AT");
}

static void atNoteResult(BG77Modem::Status st) {
  char exact[512];
  respSummary(gModem.response(), exact, sizeof(exact), true);
  if (!exact[0]) {
    copyClip(exact, sizeof(exact), st == BG77Modem::Status::Timeout ? "timeout" : "OK");
  }
  bool pos = textHasExactPos(exact) || atAsksPosition(gAtShown);
  if (pos) {
    copyClip(gLastBody, sizeof(gLastBody), "+QGPSLOC: (exact position is serial/LTE only)");
    lastSetHead("at: (position is serial/LTE only)");
    char eh[96];
    if (st == BG77Modem::Status::Timeout)
      snprintf(eh, sizeof(eh), "at: %.40s (timeout)", gAtShown[0] ? gAtShown : "AT");
    else snprintf(eh, sizeof(eh), "at: %.40s", gAtShown[0] ? gAtShown : "AT");
    sanitizeInto(gExactHead, sizeof(gExactHead), eh);
    sanitizeInto(gExactBody, sizeof(gExactBody), exact);
    gExactOverlay = true;
    return;
  }
  copyClip(gLastBody, sizeof(gLastBody), exact);
  if (st == BG77Modem::Status::Timeout) lastSetHead("at: %.40s (timeout)", gAtShown[0] ? gAtShown : "AT");
  else lastSetHead("at: %.40s", gAtShown[0] ? gAtShown : "AT");
}

static void gpsFailHead(const char* err) {
  char tmp[72];
  copyClip(tmp, sizeof(tmp), (err && err[0]) ? err : "ERROR");
  copyClip(gGpsErr, sizeof(gGpsErr), tmp);
  if (gGpsAuto) gpsAutoNote(LocRes::Modem, "modem fail");
  else lastSetHead("gps: QGPS=1 failed: %.64s", tmp);
}

static uint32_t gpsElapsedSec() {
  if (gGpsDeadline == 0) return 0;
  uint32_t cap = gGpsTimeoutMs / 1000UL;
  uint32_t start = gGpsDeadline - gGpsTimeoutMs;
  uint32_t el = (uint32_t)((millis() - start) / 1000UL);
  if (el > cap) el = cap;
  return el;
}

static bool qgpsAlreadyOn(const char* raw, BG77Modem::Status st) {
  if (st == BG77Modem::Status::Ok) return true;
  if (cmeIs(raw, 504, "session is ongoing") || cmeIs(raw, 504, "session ongoing")) return true;
  if (containsNoCase(raw, "already")) return true;
  return false;
}

static void benchGpsAdvanceFrom(int step, BG77Modem::Status st) {
  const char* raw = gModem.response();
  // CMEE and both QGPSCFG lines are best-effort.
  if (step >= 1 && step <= 3) {
    (void)st;
    gBenchStep = step + 1;
    return;
  }
  if (step == 4) {
    if (qgpsAlreadyOn(raw, st)) {
      bool already = (st != BG77Modem::Status::Ok);
      if (already) {
        gGpsAlready = true;
        benchPrint("lte gps: QGPS=1 already active");
      }
      gGpsDeadline = millis() + gGpsTimeoutMs;
      gGpsProgMs = 0;
      gBenchStep = 5;
      lastSetHead("gps: searching 0/%lus (no fix yet)", (unsigned long)(gGpsTimeoutMs / 1000UL));
      gpsBodyWrite(already ? "" : nullptr);
      return;
    }
    char err[72];
    respSummary(raw, err, sizeof(err), true);
    if (!err[0]) copyClip(err, sizeof(err), st == BG77Modem::Status::Timeout ? "timeout" : "ERROR");
    copyClip(gGpsErr, sizeof(gGpsErr), err);
    char line[120];
    snprintf(line, sizeof(line), "lte gps: QGPS=1 retry %d/5: %.60s", gGpsTries, err);
    benchPrint(line);
    gpsBodyWrite(err);
    if (gGpsTries >= 5) {
      gpsFailHead(err);
      gBenchStep = 6;
      return;
    }
    lastSetHead("gps: QGPS=1 retry %d/5", gGpsTries);
    gWaitUntil = millis() + 3000;
    return;
  }
  if (step == 5) {
    if (st == BG77Modem::Status::Ok && parseGpsFix(raw)) {
      gGpsFix = true;
      char sum[160];
      respSummary(raw, sum, sizeof(sum), true);
      gpsBodyWrite(sum);
      if (gGpsAuto) gpsApplyAcceptedFix();
      gBenchStep = 6;
      return;
    }
    uint32_t el = gpsElapsedSec();
    lastSetHead("gps: searching %lu/%lus (no fix yet)", (unsigned long)el,
                (unsigned long)(gGpsTimeoutMs / 1000UL));
    if (cmeIs(raw, 505, "not active") || cmeIs(raw, 505, "session not active")) {
      benchPrint("lte gps: session not active");
      gpsBodyWrite("session not active");
      if (gGpsTries >= 5) {
        gpsFailHead("session not active");
        gBenchStep = 6;
        return;
      }
      // Restart QGPS=1. Counts as another attempt. Do not reset the 5 min timer.
      gBenchStep = 4;
      gWaitUntil = millis() + 3000;
      return;
    }
    bool noFix = cmeIs(raw, 516, "not fixed");
    if (noFix) {
      char sum[72];
      respSummary(raw, sum, sizeof(sum), true);
      if (!sum[0]) copyClip(sum, sizeof(sum), "no fix");
      gpsBodyWrite(sum);
      if (gGpsProgMs == 0 || (uint32_t)(millis() - gGpsProgMs) >= 30000UL) {
        char line[64];
        snprintf(line, sizeof(line), "lte gps: searching %lus/%lus", (unsigned long)el,
                 (unsigned long)(gGpsTimeoutMs / 1000UL));
        benchPrint(line);
        gGpsProgMs = millis();
      }
    } else {
      char err[72];
      respSummary(raw, err, sizeof(err), true);
      if (!err[0]) copyClip(err, sizeof(err), st == BG77Modem::Status::Timeout ? "timeout" : "ERROR");
      gpsBodyWrite(err);
      char line[100];
      snprintf(line, sizeof(line), "lte gps: %.60s", err);
      benchPrint(line);
    }
    if (gGpsDeadline && (int32_t)(millis() - gGpsDeadline) >= 0) {
      if (gGpsAuto) gpsNoteNoFix();
      else lastSetHead("gps: no fix after %lus", (unsigned long)(gGpsTimeoutMs / 1000UL));
      benchPrint(gGpsAuto ? gGpsAutoSummary : "lte gps: no fix after timeout");
      gBenchStep = 6;
      return;
    }
    gWaitUntil = millis() + 5000;
    return;
  }
  if (step == 6) {
    (void)st;
    gModem.setGnssBias(false);
    beginShutdown();
  }
}

static void benchPump(bool have, BG77Modem::Status st) {
  if (have && st == BG77Modem::Status::PowerDown) {
    benchPrint("lte: POWERED DOWN");
    gModem.setGnssBias(false);
    gForcedOff = false;
    gPhase = Phase::Idle;
    gBench = BenchKind::None;
    gAtPending[0] = 0;
    gAwait = false;
    return;
  }

  if (gBench == BenchKind::At) {
    if (gBenchStep == 0 && !have) {
      if (gAtPending[0]) {
        atNoteWaiting(gAtPending);
        benchSend(gAtPending, gAtTimeoutMs);
        gBenchStep = 1;
      } else {
        gBenchStep = 2;
        gAtIdleDeadline = millis() + gAtIdleMs;
      }
      return;
    }
    if (gBenchStep == 1 && have) {
      benchPrintResp(gModem.response());
      atNoteResult(st);
      gAtPending[0] = 0;
      gBenchStep = 2;
      gAtIdleDeadline = millis() + gAtIdleMs;
      return;
    }
    if (gBenchStep == 2) {
      if (gAtPending[0]) {
        atNoteWaiting(gAtPending);
        benchSend(gAtPending, gAtTimeoutMs);
        gBenchStep = 1;
        return;
      }
      if ((int32_t)(millis() - gAtIdleDeadline) >= 0) {
        benchPrint("lte at: idle timeout, powering off");
        beginShutdown();
      }
    }
    return;
  }

  if (gBench == BenchKind::Gps) {
    if (!have) {
      if (gBenchStep == 0) {
        benchPrint("lte gps: GNSS antenna on RAK5860 GNSS connector, open sky required");
        gModem.setGnssBias(true);
        lastSetHead("gps: running");
        gWaitUntil = millis() + 4000;
        gBenchStep = 1;
        return;
      }
      if (gBenchStep == 1) {
        benchSend("AT+CMEE=2", 5000);
        return;
      }
      if (gBenchStep == 2) {
        benchSend("AT+QGPSCFG=\"outport\",\"none\"", 8000);
        return;
      }
      if (gBenchStep == 3) {
        benchSend("AT+QGPSCFG=\"priority\",0", 8000);
        return;
      }
      if (gBenchStep == 4) {
        if (gGpsTries >= 5) {
          gpsFailHead(gGpsErr[0] ? gGpsErr : "ERROR");
          gBenchStep = 6;
          return;
        }
        gGpsTries++;
        benchSend("AT+QGPS=1", 8000);
        return;
      }
      if (gBenchStep == 5) {
        if (gGpsDeadline && (int32_t)(millis() - gGpsDeadline) >= 0) {
          if (gGpsAuto) gpsNoteNoFix();
          else lastSetHead("gps: no fix after %lus", (unsigned long)(gGpsTimeoutMs / 1000UL));
          benchPrint(gGpsAuto ? gGpsAutoSummary : "lte gps: no fix after timeout");
          gBenchStep = 6;
          return;
        }
        benchSend("AT+QGPSLOC=2", 8000);
        return;
      }
      if (gBenchStep == 6) {
        benchSend("AT+QGPSEND", 8000);
        return;
      }
      return;
    }
    benchPrintResp(gModem.response());
    benchGpsAdvanceFrom(gBenchStep, st);
    return;
  }

  // lte test / lte test scan
  if (!have) {
    const char* cmd = testCmdAt(gBenchStep);
    if (!cmd) {
      beginShutdown();
      return;
    }
    benchSend(cmd, testCmdTo(gBenchStep));
    return;
  }
  benchPrintResp(gModem.response());
  if (gBenchStep == 0) {
    if (st == BG77Modem::Status::Ok) gAtPass = true;
    else if (++gBenchTries < 3) {
      gWaitUntil = millis() + 500;
      return;
    }
  }
  if (gBenchStep == 2 && st == BG77Modem::Status::Ok) noteModemFw(gModem.response());
  if (gBenchStep == 3) noteImei(gModem.response());
  if (gBenchStep == 4 && simMissingResp(gModem.response())) {
    gCpinMissing = true;
    benchPrint("SIM missing (expected tonight)");
  }
  recordTestStep(gBenchStep);
  gBenchStep++;
  gBenchTries = 0;
  if (gBenchStep >= testCmdCount()) beginShutdown();
}

static void pump(mesh::MainBoard& board) {
  gBoard = &board;
  gModem.poll();
  uint32_t now = millis();
  sampleBatt(board, now);

  if (gPhase == Phase::Shutting) {
    if (!gModem.isOff() && (uint32_t)(now - gShutT0) > kShutMs) {
      gModem.forceOff();
      gForcedOff = true;
    }
    if (gModem.isOff()) {
      gModem.setGnssBias(false);
      gModem.enableRiWake(false);
      if (gBench != BenchKind::None) {
        Serial.println(gForcedOff ? "lte: modem off (forced)" : "lte: modem off");
        if (gBench == BenchKind::Test || gBench == BenchKind::TestScan) {
          char sum[140];
          snprintf(sum, sizeof(sum), "lte test: %s AT=%s IMEI=%s FW=%s",
                   gAtPass ? "PASS" : "FAIL",
                   gAtPass ? "yes" : "no",
                   gImei[0] ? gImei : "(none)",
                   gModemFw[0] ? gModemFw : "(none)");
          Serial.println(sum);
          // Abort and GPS already wrote a final head. Do not replace those.
          if (!gAborting) {
            char head[96];
            snprintf(head, sizeof(head), "test: %.4s IMEI=%.17s FW=%.40s",
                     gAtPass ? "PASS" : "FAIL",
                     gImei[0] ? gImei : "(none)",
                     gModemFw[0] ? gModemFw : "(none)");
            lastSetHead("%s", head);
          }
        }
        gBench = BenchKind::None;
        gAtPending[0] = 0;
      }
      if (gGpsAuto) gpsAutoOnDone();
      gAborting = false;
      gLocPoll = LocPoll::None;
      if (gReboot) board.reboot();
      if (gPowerOff) board.powerOff();
      gPhase = Phase::Idle;
      gGoal = Goal::None;
      gAwait = false;
    }
    return;
  }

#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
  if (gPhase == Phase::Listening) {
    int idx = -1;
    bool woke = gModem.takeRiWake() || gModem.takeCmti(&idx);
    bool checkDue = (gMode != Mode::Off && configured() && due(gNextDue, now) &&
                     !(gLastMv > 0 && gLastMv < gMinV));
    if (gMode != Mode::Sms || gSuppressed || !smsCreds()) {
      beginShutdown();
      return;
    }
    if (woke || checkDue || gForceCheckin) {
      if (checkDue || gForceCheckin) {
        gWakeCode = gForceCheckin && gSmsWake ? 2 : 0;
        if (gBootWake) gWakeCode = 1;
        if (gLocateWake) gWakeCode = 3;
        gBootWake = false;
        gSmsWake = false;
        gLocateWake = false;
        gForceCheckin = false;
        gGoal = Goal::Checkin;
        gSessionT0 = now;
        gIdleMv = gLastMv;
        copySess();
        gNextDue = now + gInterval * 1000UL; // replaced again when the session ends
      } else {
        gGoal = Goal::Listen;
      }
      beginSmsFetch();
    }
    return;
  }
#endif

  if (gGoal == Goal::Checkin && gPhase != Phase::Shutting && gPhase != Phase::Bench &&
      gLocPoll == LocPoll::None &&
      (uint32_t)(now - gSessionT0) > kSessionMs) {
    failSession("session timeout");
    return;
  }
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
  if ((gPhase == Phase::Powering || gPhase == Phase::Bringup || gPhase == Phase::ListenCfg) &&
      gGoal == Goal::Listen && (uint32_t)(now - gSessionT0) > kListenBringupMs) {
    failSession("listen timeout");
    return;
  }
#endif

  if (gPhase == Phase::Powering) {
    if (gModem.isOff() && (uint32_t)(now - gSessionT0) > 1500) {
      if (gBench != BenchKind::None) {
        benchPrint("lte: modem did not stay on");
        gAtPass = false;
        gModem.setGnssBias(false);
        if (gBench == BenchKind::Test || gBench == BenchKind::TestScan) {
          char sum[80];
          snprintf(sum, sizeof(sum), "lte test: FAIL AT=no IMEI=(none) FW=(none)");
          Serial.println(sum);
          lastSetHead("test: FAIL AT=no");
        } else if (gBench == BenchKind::Gps) {
          if (gGpsAuto) gpsAutoNote(LocRes::Modem, "modem fail");
          else lastSetHead("gps: FAIL modem");
        } else if (gBench == BenchKind::At) {
          lastSetHead("at: %.40s (fail)", gAtShown[0] ? gAtShown : "AT");
        }
        gBench = BenchKind::None;
        gPhase = Phase::Idle;
        gAwait = false;
        if (gGpsAuto) gpsAutoOnDone();
      } else {
        failSession("power on failed");
      }
      return;
    }
    if (gModem.isReady()) {
      if (gBench != BenchKind::None) {
        gPhase = Phase::Bench;
        gAwait = false;
        if (gModem.gotRdy()) benchPrint("lte: RDY");
        else benchPrint("lte: no RDY (trying AT)");
      } else {
        gPhase = Phase::Bringup;
        gStep = 0;
        gAtTries = 0;
        gAwait = false;
      }
    }
    return;
  }

  if (gWaitUntil && (int32_t)(now - gWaitUntil) < 0) return;
  gWaitUntil = 0;

  BG77Modem::Status st = BG77Modem::Status::None;
  bool have = false;
  if (gAwait) {
    st = gModem.takeStatus();
    if (st == BG77Modem::Status::Pending || st == BG77Modem::Status::None) return;
    gAwait = false;
    have = true;
  }

  if (gPhase == Phase::Bringup) {
    if (!have) {
      startBringupStep();
      return;
    }
    onBringup(st);
    if (gPhase == Phase::Bringup && !gAwait && gWaitUntil == 0) startBringupStep();
    return;
  }
  if (gPhase == Phase::Checkin) {
    if (!have) {
      if (gWaitUntil == 0) startCheckinStep();
      return;
    }
    onCheckin(st);
    if (gPhase == Phase::Checkin && !gAwait && gWaitUntil == 0) startCheckinStep();
    return;
  }
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
  if (gPhase == Phase::ListenCfg) {
    if (!have) {
      startListenStep();
      return;
    }
    onListenCfg(st);
    if (gPhase == Phase::ListenCfg && !gAwait) startListenStep();
    return;
  }
#endif
  if (gPhase == Phase::Http) {
    if (!have) {
      if (gHsub == HSub::Prep) {
        if (gHttpPhase >= 4) {
          finishCheckin(gHttpOk);
          return;
        }
        if (!prepHttp()) failSession("http build");
      } else if (gHsub == HSub::UrlPause) {
        gModem.startRaw((const uint8_t*)gActiveUrl, strlen(gActiveUrl), 20000, nullptr);
        gAwait = true;
        gHsub = HSub::UrlWrite;
      } else if (gHsub == HSub::VerbPause) {
        const char* urc = (gHttpPhase == 2) ? "+QHTTPGET:" : "+QHTTPPOST:";
        gModem.startRaw((const uint8_t*)gHttp, gHttpLen, 90000, urc);
        gAwait = true;
        gHsub = HSub::VerbWrite;
      }
      return;
    }
    httpOnResult(st);
    if (gPhase == Phase::Http && !gAwait && gHsub == HSub::Prep) {
      if (gHttpPhase >= 4) finishCheckin(gHttpOk);
      else if (!prepHttp()) failSession("http build");
    }
    return;
  }
  if (gPhase == Phase::Sms && gLocPoll != LocPoll::None) {
    if (!have) {
      bool sent = false;
      if (gLocPoll == LocPoll::Cmgf) sent = issue("AT+CMGF=1", 5000);
      else if (gLocPoll == LocPoll::Cscs) sent = issue("AT+CSCS=\"GSM\"", 5000);
      else if (gLocPoll == LocPoll::Cmgl) sent = issue("AT+CMGL=\"REC UNREAD\"", 10000);
      else if (gLocPoll == LocPoll::Del) {
        snprintf(gCmd, sizeof(gCmd), "AT+CMGD=%d", gInbox[gLocDelIdx].index);
        sent = issue(gCmd, 8000);
      }
      if (!sent) {
        gLocPoll = LocPoll::None;
        beginShutdown();
      }
      return;
    }
    locPollOnResult(st);
    return;
  }
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
  if (gPhase == Phase::Sms) {
    if (!have) {
      if (gSmsStep == 0) issue("AT+CMGL=\"REC UNREAD\"", 10000);
      else onSms(BG77Modem::Status::None);
      return;
    }
    onSms(st);
    if (gPhase == Phase::Sms && !gAwait && gSmsStep == 0) issue("AT+CMGL=\"REC UNREAD\"", 10000);
    else if (gPhase == Phase::Sms && !gAwait && gSmsStep == 1) onSms(BG77Modem::Status::None);
    return;
  }
#endif
  if (gPhase == Phase::Bench) {
    benchPump(have, st);
  }
}

bool lteCheckinTelemSnapshot(LteTelemSnapshot* out) {
  // RAM reads only. isOff() is a driver-state flag. busyWord() is a phase name.
  // Neither powers the modem or sends AT.
  if (!out) return false;
  memset(out, 0, sizeof(*out));
  out->csq = gCsq;
  out->modem = lteTelemModemCode(gModem.isOff(), lteTelemSessionActive(busyWord()));
  out->have_checkin = gHaveCheckin;
  if (gHaveCheckin) out->checkin_age_s = (uint32_t)((millis() - gLastOkMs) / 1000UL);
  out->fails = gFailCount;
  out->batt_low = (gLastMv > 0 && gLastMv < gMinV);
  out->gps_valid = gExactValid && gpsCoordValid(gExactLat, gExactLon);
  out->gps_lat = gExactLat;
  out->gps_lon = gExactLon;
  out->gps_alt = gExactAlt;
  return true;
}

void lteCheckinShutdownModem() {
  // Driver state is Off until lteCheckinBegin(). Do not pulse PWRKEY then:
  // a high pulse on a powered-down BG77 turns it back on (see forceOff).
  if (!gModem.isOff()) {
    gModem.requestShutdown(); // AT+QPOWD=1 when the UART can take a command
    uint32_t t0 = millis();
    while (!gModem.isOff() && (uint32_t)(millis() - t0) < 3000) {
      gModem.poll();
      delay(5);
    }
    if (!gModem.isOff()) {
      // No POWERED DOWN. Datasheet off pulse: WB_IO1 / P0.17 high ~1000 ms.
      gModem.forceOff();
      uint32_t t1 = millis();
      while (!gModem.isOff() && (uint32_t)(millis() - t1) < 1300) {
        gModem.poll();
        delay(5);
      }
    }
  }
  // 3V3_S load switch. WB_IO2 is Arduino 34, nRF P1.02.
  gModem.setGnssBias(false);
}

void lteCheckinSetExecutor(void (*fn)(char* cmd, char* reply)) { gExec = fn; }

void lteCheckinSetLocationHooks(bool (*getStored)(double* lat, double* lon),
                               bool (*apply)(double lat, double lon)) {
  gGetStored = getStored;
  gApplyLoc = apply;
}

void lteCheckinSetClockHooks(uint32_t (*getNow)(), void (*setNow)(uint32_t epoch), bool (*handSet)()) {
  gClockGet = getNow;
  gClockSet = setNow;
  gClockManual = handSet;
}

bool lteCheckinWorkerCli() { return gWorkerCli; }

bool lteCheckinIsCli(const char* command) {
  if (!command) return false;
  if (strcmp(command, "lte") == 0) return true;
  if (strncmp(command, "lte ", 4) == 0) return true;
  if (strncmp(command, "get lte", 7) == 0) {
    char c = command[7];
    return c == 0 || c == '.' || c == ' ';
  }
  return strncmp(command, "set lte.", 8) == 0;
}

void lteCheckinBegin(Adafruit_LittleFS* fs, const char* meshVersion) {
  gFs = fs;
  if (meshVersion && meshVersion[0]) copyClip(gMeshVer, sizeof(gMeshVer), meshVersion);
  loadCfg();
  loadPending();
  gModem.begin();
  uint32_t now = millis();
  gNextDue = now + kBootDelayMs;
  gNextListen = now + kBootDelayMs;
  gGpsWaitBoot = true;
  gGpsSchedKind = GpsRunKind::Boot;
  gGpsRetryLeft = 3;
  gGpsNextMs = gGpsOn ? (now + kBootDelayMs + 30000UL) : 0;
  gPhase = Phase::Idle;
  Serial.println("lte: check-in armed");
  Serial.println(gTlsVerify ? "lte: TLS verify" : "lte: TLS off");
  if (!configured()) {
    Serial.println("lte: not configured (set lte.url/id/token); modem stays off");
    gLoggedCfg = true;
  }
#if defined(LTE_OTA) && LTE_OTA
  lteOtaBoot();
#endif
}

bool lteCheckinActive() {
#if defined(LTE_OTA) && LTE_OTA
  if (lteOtaBusy() || gOtaHold) return true;
#endif
  return gPhase != Phase::Idle && gPhase != Phase::Listening;
}

void lteCheckinLoop(mesh::MainBoard& board) {
#if defined(LTE_OTA) && LTE_OTA
  lteOtaNoteBoard(&board);
  if (lteOtaBusy()) {
    lteOtaLoop();
    if (lteOtaBusy()) return;
  }
  // Hold keeps a Ready modem from idleTick/startPowerOn (PWRKEY would toggle it off).
  if (gOtaHold && gPhase == Phase::Idle && !lteOtaBusy()) {
    gModem.poll();
    sampleBatt(board, millis());
    if (gModem.isOff()) {
      gOtaHold = false;
    } else if ((int32_t)(gOtaHoldUntil - millis()) > 0) {
      return;
    } else {
      gOtaHold = false;
      beginShutdown();
    }
  }
#endif
  if (gPhase == Phase::Idle) {
    gModem.poll();
    sampleBatt(board, millis());
    idleTick(millis());
  } else {
    pump(board);
  }
}

static bool putReply(char* reply, const char* s) {
  if (!reply) return true;
  // 159 chars + NUL. Single line, printable ASCII.
  sanitizeInto(reply, 160, s ? s : "");
  return true;
}

#if defined(LTE_OTA) && LTE_OTA
static const char kHelp1[] =
    "lte: status test[ scan] gps[ auto] at <c> at! <s> <c> off abort checkin last [n] ver help 2|3";
#else
static const char kHelp1[] =
    "lte: status test[ scan] gps[ auto] at <c> at! <s> <c> off abort checkin last [n] ver help 2";
#endif
static const char kHelp2[] =
    "set/get lte.url id token apn interval minv mode tls sms.allow sms.pass sms.key sms.ctr gps[.int .move .mesh .grid .last] | timeout <s> | idle <s>";
static_assert(sizeof(kHelp1) <= 160, "kHelp1 must be <=159 chars");
static_assert(sizeof(kHelp2) <= 160, "kHelp2 must be <=159 chars");

static const char* modeName() {
  if (gMode == Mode::Off) return "off";
  if (gMode == Mode::Sms) return "sms";
  return "periodic";
}

static const char* runName() { return busyWord(); }

static const char* modemName() {
  if (gPhase == Phase::Shutting) return "shutting";
  if (gPhase == Phase::Powering) return "powering";
  if (gModem.isOff()) return "off";
  return "on";
}

static void printLteHelp() {
  Serial.println("lte commands:");
  Serial.println("  lte status        one-line status; serial also prints the long dump");
  Serial.println("  lte test [scan]   modem self-test (scan = AT+COPS=? ~180s)");
  Serial.println("  lte gps           GNSS bench fix (IO2 / 3V3_S, up to 5 min, any fix)");
  Serial.println("  lte gps auto      one auto-location now (300 s, quality filter, apply rules)");
  Serial.println("  lte at <cmd>      raw AT; modem stays on until idle");
  Serial.println("  lte at! <sec> <cmd>  AT with timeout 1..180 s");
  Serial.println("  lte timeout <sec> default AT timeout (1..180, default 10); also get/set lte.timeout");
  Serial.println("  lte idle <sec>    AT session idle before power-off (10..600, default 120); also get/set lte.idle");
  Serial.println("  lte off           power modem off now");
  Serial.println("  lte abort         stop test/check-in/gps/at and power off");
  Serial.println("  lte checkin       queue one HTTPS check-in");
  Serial.println("  lte last [n]      paged result of test/gps/at/user check-in");
  Serial.println("  lte ver           name, semver, seq, build id, board, ota");
#if defined(LTE_OTA) && LTE_OTA
  Serial.println("  lte help [2|3]    short command pages");
  Serial.println("  lte update check|start [force]|status|auto|abort|clear|local");
  Serial.println("  lte update local      serial only; skips the ed25519 signature");
  Serial.println("  lte ufs put|ls|rm serial only (bench). put: lte ufs put <name> <size>");
  Serial.println("  get/set lte.ota.url   https manifest, max 255 (- or empty = channel default)");
  Serial.println("  get/set lte.ota.channel  beta (default) or stable");
  Serial.println("  get/set lte.ota.minv  OTA battery gate 3300..4300 (default 3900)");
  Serial.println("  get/set lte.ota.pubkey  64 hex override; - or default = built-in; none refused");
  Serial.println("  get/set lte.ota.auto  on|off (default off)");
  Serial.println("  get/set lte.ota.check hours 1..720 (default 24); lte.ota.auto.hours is the old name");
#else
  Serial.println("  lte help [2]      short command pages");
#endif
  Serial.println("  get/set lte.url|id|token|apn|interval|minv|mode|tls|sms.allow|sms.pass|sms.key|sms.ctr");
  Serial.println("  lte.tls verify|off (default verify). off is USB serial only");
  Serial.println("  lte.sms.key 16..64; get shows set or (none); serial or mesh admin");
  Serial.println("  lte.sms.ctr 0..4294967295; get prints the number; set is serial or mesh admin");
  Serial.println("  get/set lte.gps on|off (default on); .interval 0..168 h (12); .move 10..20000 m (200)");
  Serial.println("  get/set lte.gps.mesh off|coarse (default coarse); .grid 100..50000 m (1000)");
  Serial.println("  get/set lte.clock.auto on|off (default on) GPS/network time sets the clock");
  Serial.println("  get lte.gps.last  auto summary (exact on serial/LTE/mesh admin; coarse in adverts)");
  Serial.println("  set lte.gps.last -  clear that RAM summary; any other value is Err - read only");
  Serial.println("  get lte.token     (none), set, or set ...last4 - never the token");
  Serial.println("  get lte.sms.pass  set or (none)");
}

static bool replyHelp(char* reply, bool remote, int page) {
  if (!remote) printLteHelp();
  return putReply(reply, page == 2 ? kHelp2 : kHelp1);
}

static bool replyStatus(char* reply) {
  char batt[16];
  if (gLastMv) snprintf(batt, sizeof(batt), "%umV", (unsigned)gLastMv);
  else copyClip(batt, sizeof(batt), "none");
  char line[256];
  snprintf(line, sizeof(line),
           "mode=%.16s int=%lu cfg=%.3s modem=%.16s run=%.16s last=%.28s fails=%u csq=%d batt=%.12s tls=%s",
           modeName(), (unsigned long)gInterval, configured() ? "yes" : "no", modemName(), runName(),
           gLastResult[0] ? gLastResult : "none", (unsigned)gFailCount, gCsq, batt,
           gTlsVerify ? "verify" : "off");
  return putReply(reply, line);
}

struct AdminAuthGuard {
  explicit AdminAuthGuard(bool v) { gAdminAuth = v; }
  ~AdminAuthGuard() { gAdminAuth = false; }
};

static bool exactAllowed(bool remote) {
  return gpsExactAllowed(remote, lteCheckinWorkerCli(), gAdminAuth);
}

static bool startsNoCaseAt(const char* s, const char* lit) {
  if (!s || !lit) return false;
  for (; *lit; s++, lit++) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    char d = *lit;
    if (d >= 'A' && d <= 'Z') d = (char)(d - 'A' + 'a');
    if (c != d) return false;
  }
  return true;
}

// Mesh result pages must not carry a GNSS fix. Storage is already coarse;
// this is the backstop for a +QGPSLOC line or a lat=/lon= number.
static void redactMeshPosition(char* s, size_t cap) {
  if (!s || cap < 2) return;
  char out[160];
  size_t lim = cap < sizeof(out) ? cap : sizeof(out);
  size_t w = 0;
  const char* p = s;
  while (*p && w + 1 < lim) {
    if (startsNoCaseAt(p, "+qgpsloc")) {
      const char* msg = "+QGPSLOC: (exact position is serial/LTE only)";
      size_t ml = strlen(msg);
      if (w + ml + 1 > lim) break;
      memcpy(out + w, msg, ml);
      w += ml;
      p += 8;
      while (*p && *p != '|' && *p != ';') p++;
      continue;
    }
    if (startsNoCaseAt(p, "lat=") || startsNoCaseAt(p, "lon=")) {
      p += 4;
      if (*p == '+' || *p == '-') p++;
      while ((*p >= '0' && *p <= '9') || *p == '.') p++;
      continue;
    }
    out[w++] = *p++;
  }
  out[w] = 0;
  memcpy(s, out, w + 1);
}

static bool replyLastPage(int page, char* reply, bool remote) {
  const char* head = gLastHead;
  const char* body = gLastBody;
  if (exactAllowed(remote) && gExactOverlay) {
    if (gExactHead[0]) head = gExactHead;
    body = gExactBody;
  }
  if (!head || !head[0]) return putReply(reply, "(no result yet)");
  size_t headLen = strlen(head);
  size_t bodyLen = (body && body[0]) ? strlen(body) : 0;
  size_t len = headLen + (bodyLen ? 3 + bodyLen : 0);
  const int pageSz = 140;
  int m = (int)((len + (size_t)pageSz - 1) / (size_t)pageSz);
  if (m < 1) m = 1;
  if (page < 1 || page > m) {
    char e[32];
    snprintf(e, sizeof(e), "Err - page 1..%d", m);
    return putReply(reply, e);
  }
  size_t off = (size_t)(page - 1) * (size_t)pageSz;
  size_t n = len - off;
  if (n > (size_t)pageSz) n = (size_t)pageSz;
  char buf[160];
  int pref = snprintf(buf, sizeof(buf), "[%d/%d] ", page, m);
  if (pref < 0 || (size_t)pref + 1 >= sizeof(buf)) return putReply(reply, "Err - page");
  // "[nn/nn] " is 8 chars. 8 + 140 = 148, under the 159-char reply cap.
  if ((size_t)pref + n >= 160) n = 159 - (size_t)pref;
  for (size_t i = 0; i < n; i++) {
    size_t idx = off + i;
    char c;
    if (idx < headLen) c = head[idx];
    else if (idx < headLen + 3) c = " | "[idx - headLen];
    else c = body[idx - headLen - 3];
    buf[pref + (int)i] = c;
  }
  buf[pref + (int)n] = 0;
  if (!exactAllowed(remote)) redactMeshPosition(buf, sizeof(buf));
  return putReply(reply, buf);
}

static bool replyToken(char* reply) {
  if (!gToken[0] || strstr(gToken, "REPLACE") != nullptr) return putReply(reply, "(none)");
  size_t n = strlen(gToken);
  if (n >= 12) {
    char tail[5];
    memcpy(tail, gToken + (n - 4), 4);
    tail[4] = 0;
    char b[16];
    snprintf(b, sizeof(b), "set ...%.4s", tail);
    return putReply(reply, b);
  }
  return putReply(reply, "set");
}

static bool atIdle() {
  return gPhase == Phase::Bench && gBench == BenchKind::At && gBenchStep == 2 && !gAwait;
}

static void printLteStatus() {
  const char* mode = (gMode == Mode::Off) ? "off" : (gMode == Mode::Sms) ? "sms" : "periodic";
  const char* mst = "off";
  if (gPhase == Phase::Shutting) mst = "shutting";
  else if (gPhase == Phase::Powering) mst = "powering";
  else if (gPhase == Phase::Bench && gBench == BenchKind::At) mst = "on (at session)";
  else if (gPhase == Phase::Bench) mst = "on (test)";
  else if (!gModem.isOff()) mst = gModem.isReady() ? "on" : "busy";
  uint32_t now = millis();
  int32_t age = (gLastDoneMs == 0) ? -1 : (int32_t)((now - gLastDoneMs) / 1000UL);
  int32_t next = 0;
  if (gNextDue) {
    // Signed difference first: (uint32 - uint32) / 1000L is unsigned on ARM.
    next = (int32_t)(gNextDue - now) / 1000L;
    if (next < 0) next = 0;
  }
  Serial.println("lte status:");
  Serial.print("  mode: ");
  Serial.println(mode);
  Serial.print("  interval: ");
  Serial.print((unsigned long)gInterval);
  Serial.println(" s");
  Serial.print("  configured: ");
  Serial.println(configured() ? "yes" : "no");
  Serial.print("  last: ");
  if (gLastResult[0]) {
    Serial.print(gLastResult);
    if (age >= 0) {
      Serial.print("  age ");
      Serial.print((long)age);
      Serial.print(" s");
    }
    Serial.println();
  } else {
    Serial.println("(none)");
  }
  Serial.print("  fails: ");
  Serial.print((unsigned)gFailCount);
  Serial.print("  next: ");
  if (gMode == Mode::Off) Serial.println("mode off");
  else if (!configured()) Serial.println("not configured");
  else {
    Serial.print((long)next);
    Serial.println(" s");
  }
  Serial.print("  modem: ");
  Serial.println(mst);
  Serial.print("  run: ");
  Serial.println(runName());
  Serial.print("  csq: ");
  Serial.print(gCsq);
  Serial.print("  imei: ");
  Serial.println(gImei[0] ? gImei : "(none)");
  if (gModemFw[0]) {
    Serial.print("  fw: ");
    Serial.println(gModemFw);
  }
  Serial.println(gTlsVerify ? "  TLS: verify" : "  TLS: off");
  Serial.print("  battery: ");
  if (gLastMv) {
    Serial.print((unsigned)gLastMv);
    Serial.print(" mV");
  } else {
    Serial.print("(none)");
  }
  Serial.print("  low: ");
  Serial.println((gLastMv > 0 && gLastMv < gMinV) ? "yes" : "no");
  Serial.print("  gps: ");
  Serial.print(gGpsOn ? "on" : "off");
  Serial.print("  int ");
  Serial.print((unsigned long)gGpsIntHours);
  Serial.print(" h  move ");
  Serial.print((unsigned long)gGpsMoveM);
  Serial.print(" m  mesh ");
  Serial.print(gGpsMesh == GpsMesh::Coarse ? "coarse" : "off");
  Serial.print("  grid ");
  Serial.print((unsigned long)gGpsGridM);
  Serial.println(" m");
  Serial.print("  gps last: ");
  {
    char shown[96];
    copyClip(shown, sizeof(shown), gGpsAutoSummary[0] ? gGpsAutoSummary : "(none)");
    redactMeshPosition(shown, sizeof(shown));
    Serial.println(shown);
  }
  Serial.print("  gps next: ");
  if (!gGpsOn) Serial.println("off");
  else if (gBench == BenchKind::Gps && gGpsAuto) Serial.println("running");
  else if (gGpsNextMs == 0) Serial.println("none");
  else {
    int32_t gn = (int32_t)(gGpsNextMs - now) / 1000L;
    if (gn < 0) gn = 0;
    Serial.print((long)gn);
    Serial.println(" s");
  }
}

static bool queueAtCmd(const char* cmd, uint32_t timeoutMs, char* reply) {
  while (*cmd == ' ') cmd++;
  if (*cmd == 0) return putReply(reply, "Err - empty AT");
  if (strlen(cmd) >= sizeof(gAtPending)) return putReply(reply, "Err - AT too long");
  if (timeoutMs < 1000) timeoutMs = 1000;
  if (timeoutMs > 180000) timeoutMs = 180000;
  if (lteBusy() && !atIdle()) return putReply(reply, "Err - lte busy");
  gAtTimeoutMs = timeoutMs;
  copyClip(gAtPending, sizeof(gAtPending), cmd);
  atNoteWaiting(cmd);
  if (atIdle()) {
    gAtIdleDeadline = millis() + gAtIdleMs;
    return putReply(reply, "OK sent - read: lte last");
  }
  if (!startBench(BenchKind::At)) {
    gAtPending[0] = 0;
    lastSetHead("at: %.40s (fail)", gAtShown[0] ? gAtShown : "AT");
    return putReply(reply, "Err - power on");
  }
  return putReply(reply, "OK sent - read: lte last");
}

bool lteCheckinHandleCli(char* command, char* reply, bool remote, bool adminAuth) {
  if (!command || !reply) return false;
  AdminAuthGuard auth(adminAuth);
#if defined(LTE_OTA) && LTE_OTA
  if (lteOtaHandleCli(command, reply, remote, adminAuth)) return true;
#endif
  if (strcmp(command, "lte") == 0 || strcmp(command, "lte help") == 0 || strcmp(command, "lte help 1") == 0) {
    return replyHelp(reply, remote, 1);
  }
  if (strcmp(command, "lte help 2") == 0) return replyHelp(reply, remote, 2);
  if (strcmp(command, "lte status") == 0) {
    if (!remote) printLteStatus();
    return replyStatus(reply);
  }
  if (strcmp(command, "lte last") == 0) return replyLastPage(1, reply, remote);
  if (strncmp(command, "lte last ", 9) == 0) {
    const char* a = command + 9;
    if (*a < '1' || *a > '9') return putReply(reply, "Err - page");
    char* end = nullptr;
    long p = strtol(a, &end, 10);
    if (end == a || *end != 0 || p < 1 || p > 99) return putReply(reply, "Err - page");
    return replyLastPage((int)p, reply, remote);
  }
  if (strcmp(command, "lte test") == 0 || strcmp(command, "lte test scan") == 0) {
    if (lteBusy()) return putReply(reply, "Err - lte busy");
    BenchKind k = (strcmp(command, "lte test scan") == 0) ? BenchKind::TestScan : BenchKind::Test;
    if (k == BenchKind::TestScan) {
      Serial.println("lte test: COPS=? scan needs RF + antenna and can take minutes");
    }
    if (!startBench(k)) {
      lastSetHead("test: FAIL AT=no");
      return putReply(reply, "Err - power on");
    }
    return putReply(reply, "OK started - read result: lte last");
  }
  if (strcmp(command, "lte gps auto") == 0) {
    if (lteBusy()) return putReply(reply, "Err - lte busy");
    if (gLastMv > 0 && gLastMv < gMinV) return putReply(reply, "Err - low battery");
    if (!startGpsAuto(GpsRunKind::Locate)) return putReply(reply, "Err - power on");
    return putReply(reply, "OK started (up to 5 min) - read: lte last");
  }
  if (strcmp(command, "lte gps") == 0) {
    if (lteBusy()) return putReply(reply, "Err - lte busy");
    gGpsAuto = false;
    if (!startBench(BenchKind::Gps)) {
      lastSetHead("gps: FAIL modem");
      return putReply(reply, "Err - power on");
    }
    return putReply(reply, "OK started (up to 5 min) - read: lte last");
  }
  if (strcmp(command, "lte abort") == 0) {
#if defined(LTE_OTA) && LTE_OTA
    if (lteOtaBusy()) {
      lteOtaRequestAbort();
      return putReply(reply, "OK - aborting");
    }
    if (gOtaHold) gOtaHold = false;
#endif
    if (gPhase == Phase::Idle && gModem.isOff()) return putReply(reply, "Err - nothing running");
    gAborting = true;
    gAtPending[0] = 0;
    gForceCheckin = false;
    lastMarkAborted();
    gGoal = Goal::None;
    Serial.println("lte: abort");
    beginShutdown();
    return putReply(reply, "OK - aborting");
  }
  if (strcmp(command, "lte off") == 0) {
#if defined(LTE_OTA) && LTE_OTA
    if (lteOtaBusy()) {
      lteOtaRequestAbort();
      return putReply(reply, "OK - aborting");
    }
    if (gOtaHold) gOtaHold = false;
#endif
    if (gModem.isOff() && gPhase == Phase::Idle) return putReply(reply, "OK - already off");
    if (gBench != BenchKind::None || gGoal != Goal::None || gUserCheckin || gPhase != Phase::Idle) {
      gAborting = true;
      lastMarkAborted();
    }
    gAtPending[0] = 0;
    gGoal = Goal::None;
    beginShutdown();
    return putReply(reply, "OK");
  }
  if (strncmp(command, "lte timeout", 11) == 0 && (command[11] == 0 || command[11] == ' ')) {
    const char* v = (command[11] == ' ') ? command + 12 : "";
    while (*v == ' ') v++;
    char* end = nullptr;
    long s = (*v >= '0' && *v <= '9') ? strtol(v, &end, 10) : 0;
    if (end == v || (end && *end) || s < 1 || s > 180) return putReply(reply, "Err - 1..180");
    gAtTimeoutMs = (uint32_t)s * 1000UL;
    return putReply(reply, "OK");
  }
  if (strncmp(command, "lte idle", 8) == 0 && (command[8] == 0 || command[8] == ' ')) {
    const char* v = (command[8] == ' ') ? command + 9 : "";
    while (*v == ' ') v++;
    char* end = nullptr;
    long s = (*v >= '0' && *v <= '9') ? strtol(v, &end, 10) : 0;
    if (end == v || (end && *end) || s < 10 || s > 600) return putReply(reply, "Err - 10..600");
    gAtIdleMs = (uint32_t)s * 1000UL;
    return putReply(reply, "OK");
  }
  if (strncmp(command, "lte at! ", 8) == 0) {
    char* end = nullptr;
    long s = strtol(command + 8, &end, 10);
    if (end == command + 8 || s < 1 || s > 180) return putReply(reply, "Err - lte at! <sec> <cmd>");
    while (*end == ' ') end++;
    if (!exactAllowed(remote) && atAsksPosition(end))
      return putReply(reply, "Err - position is serial/LTE only");
    if (lteBusy() && !atIdle()) return putReply(reply, "Err - lte busy");
    return queueAtCmd(end, (uint32_t)s * 1000UL, reply);
  }
  if (strncmp(command, "lte at ", 7) == 0) {
    if (!exactAllowed(remote) && atAsksPosition(command + 7))
      return putReply(reply, "Err - position is serial/LTE only");
    if (lteBusy() && !atIdle()) return putReply(reply, "Err - lte busy");
    return queueAtCmd(command + 7, gAtTimeoutMs, reply);
  }
  if (strcmp(command, "lte ver") == 0) {
#ifdef FORK_BUILD_ID
    const char* bid = FORK_BUILD_ID;
#else
    const char* bid = "unknown";
#endif
#ifdef LTE_OTA_BOARD
    const char* board = LTE_OTA_BOARD;
#else
    const char* board = "unknown";
#endif
#if defined(LTE_OTA) && LTE_OTA
    const char* ota = "1";
#else
    const char* ota = "0";
#endif
    char line[160];
    snprintf(line, sizeof(line), "%s %s seq %lu build %s board %s ota=%s", FIRMWARE_NAME, FORK_VERSION,
             (unsigned long)FW_OTA_SEQ, bid, board, ota);
    return putReply(reply, line);
  }
  if (strcmp(command, "lte checkin") == 0) {
    if (gMode == Mode::Off) return putReply(reply, "Err - mode off");
    if (!configured()) return putReply(reply, "Err - not configured");
    if (lteBusy() && gPhase != Phase::Listening) return putReply(reply, "Err - lte busy");
    gForceCheckin = true;
    gUserCheckin = true;
    lastBegin("checkin", "checkin: running");
    if (gPhase == Phase::Idle || gPhase == Phase::Listening) gNextDue = millis();
    return putReply(reply, "OK");
  }
  if (strcmp(command, "get lte") == 0) {
    const char* mode = (gMode == Mode::Off) ? "off" : (gMode == Mode::Sms) ? "sms" : "periodic";
    char line[160];
    snprintf(line, sizeof(line), "m=%s i=%lu v=%u id=%s sms=%s sup=%d",
             mode, (unsigned long)gInterval, (unsigned)gMinV, gId,
             smsCreds() ? "on" : "off", gSuppressed ? 1 : 0);
    return putReply(reply, line);
  }
  if (strncmp(command, "get lte.", 8) == 0) {
    const char* k = command + 8;
    if (strcmp(k, "url") == 0) return putReply(reply, gUrl);
    if (strcmp(k, "id") == 0) return putReply(reply, gId);
    if (strcmp(k, "token") == 0) return replyToken(reply);
    if (strcmp(k, "apn") == 0) return putReply(reply, gApn[0] ? gApn : "(empty)");
    if (strcmp(k, "interval") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%lu", (unsigned long)gInterval);
      return putReply(reply, b);
    }
    if (strcmp(k, "minv") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%u", (unsigned)gMinV);
      return putReply(reply, b);
    }
    if (strcmp(k, "mode") == 0) {
      const char* mode = (gMode == Mode::Off) ? "off" : (gMode == Mode::Sms) ? "sms" : "periodic";
      return putReply(reply, mode);
    }
    if (strcmp(k, "sms.allow") == 0) return putReply(reply, gAllow[0] ? gAllow : "(empty)");
    if (strcmp(k, "sms.pass") == 0) return putReply(reply, secretLabel(gPass));
    if (strcmp(k, "sms.key") == 0) return putReply(reply, secretLabel(gSmsKey));
    if (strcmp(k, "sms.ctr") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%lu", (unsigned long)gSmsCtr);
      return putReply(reply, b);
    }
    if (strcmp(k, "tls") == 0) return putReply(reply, gTlsVerify ? "verify" : "off");
    if (strcmp(k, "timeout") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%lu", (unsigned long)(gAtTimeoutMs / 1000UL));
      return putReply(reply, b);
    }
    if (strcmp(k, "idle") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%lu", (unsigned long)(gAtIdleMs / 1000UL));
      return putReply(reply, b);
    }
    if (strcmp(k, "gps") == 0) return putReply(reply, gGpsOn ? "on" : "off");
    if (strcmp(k, "clock.auto") == 0) return putReply(reply, gClockAuto ? "on" : "off");
    if (strcmp(k, "gps.interval") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%lu", (unsigned long)gGpsIntHours);
      return putReply(reply, b);
    }
    if (strcmp(k, "gps.move") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%lu", (unsigned long)gGpsMoveM);
      return putReply(reply, b);
    }
    if (strcmp(k, "gps.mesh") == 0) return putReply(reply, gGpsMesh == GpsMesh::Coarse ? "coarse" : "off");
    if (strcmp(k, "gps.grid") == 0) {
      char b[16];
      snprintf(b, sizeof(b), "%lu", (unsigned long)gGpsGridM);
      return putReply(reply, b);
    }
    if (strcmp(k, "gps.last") == 0) {
      if (exactAllowed(remote) && gExactSummary[0]) return putReply(reply, gExactSummary);
      return putReply(reply, gGpsAutoSummary[0] ? gGpsAutoSummary : "(none)");
    }
    return putReply(reply, "Err - unknown lte key");
  }
  if (strcmp(command, "lte") == 0 || strncmp(command, "lte ", 4) == 0) {
    return putReply(reply, "Err - unknown, try: lte help");
  }
  if (strncmp(command, "set lte.", 8) != 0) return false;
  const char* rest = command + 8;
  bool ok = false;
  if (strncmp(rest, "url ", 4) == 0) {
    char tmp[120];
    trimCopy(tmp, sizeof(tmp), rest + 4);
    size_t n = strlen(tmp);
    if (n && tmp[n - 1] == '/') tmp[n - 1] = 0;
    if (!validUrl(tmp)) return putReply(reply, "Err - https origin only");
    copyClip(gUrl, sizeof(gUrl), tmp);
    gLoggedCfg = false;
    ok = true;
  } else if (strncmp(rest, "id ", 3) == 0) {
    char tmp[40];
    trimCopy(tmp, sizeof(tmp), rest + 3);
    if (!validId(tmp)) return putReply(reply, "Err - bad id");
    copyClip(gId, sizeof(gId), tmp);
    gLoggedCfg = false;
    ok = true;
  } else if (strncmp(rest, "token ", 6) == 0) {
    char tmp[88];
    trimCopy(tmp, sizeof(tmp), rest + 6);
    size_t n = strlen(tmp);
    if (n < 1 || n > 80) return putReply(reply, "Err - bad token");
    for (size_t i = 0; i < n; i++) {
      if (tmp[i] == ' ' || tmp[i] == '"' || tmp[i] == '\r') return putReply(reply, "Err - bad token");
    }
    copyClip(gToken, sizeof(gToken), tmp);
    gLoggedToken = false;
    gLoggedCfg = false;
    ok = true;
  } else if (strncmp(rest, "apn", 3) == 0 && (rest[3] == 0 || rest[3] == ' ')) {
    const char* v = (rest[3] == ' ') ? rest + 4 : "";
    char tmp[64];
    trimCopy(tmp, sizeof(tmp), v);
    if (strchr(tmp, '"')) return putReply(reply, "Err - bad apn");
    copyClip(gApn, sizeof(gApn), tmp);
    ok = true;
  } else if (strncmp(rest, "interval ", 9) == 0) {
    long sec = strtol(rest + 9, nullptr, 10);
    if (sec < kMinInterval || sec > kMaxInterval) return putReply(reply, "Err - 60..604800");
    gInterval = (uint32_t)sec;
    ok = true;
  } else if (strncmp(rest, "minv ", 5) == 0) {
    long mv = strtol(rest + 5, nullptr, 10);
    if (mv < 3000 || mv > 4300) return putReply(reply, "Err - 3000..4300");
    gMinV = (uint16_t)mv;
    ok = true;
  } else if (strncmp(rest, "mode ", 5) == 0) {
    char tmp[16];
    trimCopy(tmp, sizeof(tmp), rest + 5);
    if (strcmp(tmp, "off") == 0) gMode = Mode::Off;
    else if (strcmp(tmp, "periodic") == 0) gMode = Mode::Periodic;
    else if (strcmp(tmp, "sms") == 0) {
#if defined(LTE_SMS_ENABLE) && LTE_SMS_ENABLE
      gMode = Mode::Sms;
#else
      return putReply(reply, "Err - sms disabled (build without LTE_SMS_ENABLE)");
#endif
    } else return putReply(reply, "Err - off|periodic|sms");
    gSuppressed = false;
    gLoggedSmsOff = false;
    if (gMode == Mode::Sms) gNextListen = millis();
    ok = true;
  } else if (strncmp(rest, "sms.allow", 9) == 0 && (rest[9] == 0 || rest[9] == ' ')) {
    const char* v = (rest[9] == ' ') ? rest + 10 : "";
    char tmp[88];
    tmp[0] = 0;
    int count = 0;
    char scratch[88];
    trimCopy(scratch, sizeof(scratch), v);
    char* save = nullptr;
    for (char* tok = strtok_r(scratch, ",", &save); tok; tok = strtok_r(nullptr, ",", &save)) {
      while (*tok == ' ') tok++;
      char num[24];
      normNumber(num, sizeof(num), tok);
      if (num[0] == 0) continue;
      if (count >= kMaxAllow) return putReply(reply, "Err - max 4 numbers");
      if (count) strncat(tmp, ",", sizeof(tmp) - strlen(tmp) - 1);
      strncat(tmp, num, sizeof(tmp) - strlen(tmp) - 1);
      count++;
    }
    copyClip(gAllow, sizeof(gAllow), tmp);
    gLoggedSmsOff = false;
    ok = true;
  } else if (strncmp(rest, "gps.last", 8) == 0 && (rest[8] == 0 || rest[8] == ' ')) {
    const char* v = (rest[8] == ' ') ? rest + 9 : "";
    while (*v == ' ') v++;
    if (strcmp(v, "-") != 0) return putReply(reply, "Err - read only");
    // RAM summary only. The stored fix_lat/fix_lon stay.
    gGpsAutoSummary[0] = 0;
    gExactSummary[0] = 0;
    gExactHead[0] = 0;
    gExactOverlay = false;
    return putReply(reply, "OK");
  } else if (strncmp(rest, "timeout", 7) == 0 && (rest[7] == 0 || rest[7] == ' ')) {
    const char* v = (rest[7] == ' ') ? rest + 8 : "";
    while (*v == ' ') v++;
    char* end = nullptr;
    long s = (*v >= '0' && *v <= '9') ? strtol(v, &end, 10) : 0;
    if (end == v || (end && *end) || s < 1 || s > 180) return putReply(reply, "Err - 1..180");
    gAtTimeoutMs = (uint32_t)s * 1000UL;
    return putReply(reply, "OK");
  } else if (strncmp(rest, "idle", 4) == 0 && (rest[4] == 0 || rest[4] == ' ')) {
    const char* v = (rest[4] == ' ') ? rest + 5 : "";
    while (*v == ' ') v++;
    char* end = nullptr;
    long s = (*v >= '0' && *v <= '9') ? strtol(v, &end, 10) : 0;
    if (end == v || (end && *end) || s < 10 || s > 600) return putReply(reply, "Err - 10..600");
    gAtIdleMs = (uint32_t)s * 1000UL;
    return putReply(reply, "OK");
  } else if (strncmp(rest, "sms.ctr", 7) == 0 && (rest[7] == 0 || rest[7] == ' ')) {
    if (remote && !adminAuth) return putReply(reply, "Err - serial only");
    const char* v = (rest[7] == ' ') ? rest + 8 : "";
    char tmp[16];
    trimCopy(tmp, sizeof(tmp), v);
    uint32_t c = 0;
    if (!parseU32(tmp, &c)) return putReply(reply, "Err - 0..4294967295");
    gSmsCtr = c;
    ok = true;
  } else if (strncmp(rest, "gps.interval ", 13) == 0) {
    long h = strtol(rest + 13, nullptr, 10);
    if (h < 0 || h > 168) return putReply(reply, "Err - 0..168");
    gGpsIntHours = (uint32_t)h;
    if (gGpsOn && gGpsIntHours == 0) {
      // keep any pending boot run; no periodic after that
    } else if (gGpsOn && gGpsNextMs == 0 && gGpsIntHours > 0) {
      gGpsSchedKind = GpsRunKind::Periodic;
      gGpsNextMs = millis() + gpsIntervalMs(gGpsIntHours);
    }
    ok = true;
  } else if (strncmp(rest, "gps.move ", 9) == 0) {
    long m = strtol(rest + 9, nullptr, 10);
    if (m < 10 || m > 20000) return putReply(reply, "Err - 10..20000");
    gGpsMoveM = (uint32_t)m;
    ok = true;
  } else if (strncmp(rest, "gps.mesh ", 9) == 0) {
    char tmp[12];
    trimCopy(tmp, sizeof(tmp), rest + 9);
    if (strcmp(tmp, "off") == 0) gGpsMesh = GpsMesh::Off;
    else if (strcmp(tmp, "coarse") == 0) gGpsMesh = GpsMesh::Coarse;
    else return putReply(reply, "Err - off|coarse");
    ok = true;
  } else if (strncmp(rest, "gps.grid ", 9) == 0) {
    char* end = nullptr;
    long m = strtol(rest + 9, &end, 10);
    if (end == rest + 9 || (end && *end != 0) || m < 100 || m > 50000)
      return putReply(reply, "Err - 100..50000");
    gGpsGridM = (uint32_t)m;
    ok = true;
  } else if (strncmp(rest, "clock.auto", 10) == 0 && (rest[10] == 0 || rest[10] == ' ')) {
    char tmp[8];
    trimCopy(tmp, sizeof(tmp), rest[10] == ' ' ? rest + 11 : "");
    if (strcmp(tmp, "on") == 0) gClockAuto = true;
    else if (strcmp(tmp, "off") == 0) gClockAuto = false;
    else return putReply(reply, "Err - on|off");
    ok = true;
  } else if (strncmp(rest, "gps ", 4) == 0) {
    char tmp[8];
    trimCopy(tmp, sizeof(tmp), rest + 4);
    if (strcmp(tmp, "on") == 0) {
      bool was = gGpsOn;
      gGpsOn = true;
      if (!was && gGpsNextMs == 0) {
        gGpsSchedKind = GpsRunKind::Boot;
        gGpsWaitBoot = false;
        gGpsNextMs = millis();
      }
    } else if (strcmp(tmp, "off") == 0) {
      gGpsOn = false;
      gGpsNextMs = 0;
    } else return putReply(reply, "Err - on|off");
    ok = true;
  } else if (strncmp(rest, "tls", 3) == 0 && (rest[3] == 0 || rest[3] == ' ')) {
    if (remote) return putReply(reply, "Err - serial only");
    const char* v = (rest[3] == ' ') ? rest + 4 : "";
    char tmp[12];
    trimCopy(tmp, sizeof(tmp), v);
    if (strcmp(tmp, "off") == 0) gTlsVerify = false;
    else if (strcmp(tmp, "verify") == 0) gTlsVerify = true;
    else return putReply(reply, "Err - verify|off");
    ok = true;
  } else if (strncmp(rest, "sms.key", 7) == 0 && (rest[7] == 0 || rest[7] == ' ')) {
    if (remote && !adminAuth) return putReply(reply, "Err - serial only");
    const char* v = (rest[7] == ' ') ? rest + 8 : "";
    char tmp[68];
    trimCopy(tmp, sizeof(tmp), v);
    size_t n = strlen(tmp);
    if (n != 0 && (n < 16 || n > 64)) return putReply(reply, "Err - 16..64");
    for (size_t i = 0; i < n; i++) {
      unsigned char c = (unsigned char)tmp[i];
      if (c < 33 || c > 126) return putReply(reply, "Err - 16..64");
    }
    copyClip(gSmsKey, sizeof(gSmsKey), tmp);
    ok = true;
  } else if (strncmp(rest, "sms.pass", 8) == 0 && (rest[8] == 0 || rest[8] == ' ')) {
    const char* v = (rest[8] == ' ') ? rest + 9 : "";
    char tmp[36];
    trimCopy(tmp, sizeof(tmp), v);
    if (strchr(tmp, ' ')) return putReply(reply, "Err - no spaces");
    if (strlen(tmp) > 32) return putReply(reply, "Err - too long");
    copyClip(gPass, sizeof(gPass), tmp);
    gLoggedSmsOff = false;
    ok = true;
  } else {
    return putReply(reply, "Err - unknown lte key");
  }
  if (ok && !saveCfg()) return putReply(reply, "Err - prefs");
  return putReply(reply, "OK");
}

#if defined(LTE_OTA) && LTE_OTA
BG77Modem& lteBridgeModem() { return gModem; }
const char* lteBridgeApn() { return gApn; }
uint16_t lteBridgeBattMv() { return gLastMv; }
uint16_t lteBridgeForceBatt(mesh::MainBoard* board) {
  gLastVsample = 0;
  if (board) sampleBatt(*board, millis());
  return gLastMv;
}
bool lteBridgePhaseIdle() { return gPhase == Phase::Idle; }
const char* lteBridgeBusyWord() { return busyWord(); }
void lteBridgeReleaseIdle() {
#if defined(LTE_OTA) && LTE_OTA
  // Idle AT session: leave the modem powered and hold it the way `lte ufs put` does.
  if (atIdle() && gAtPending[0] == 0) {
    gBench = BenchKind::None;
    gBenchStep = 0;
    gAtPending[0] = 0;
    gAwait = false;
    gGoal = Goal::None;
    gPhase = Phase::Idle;
    gOtaHold = true;
    gOtaHoldUntil = millis() + 180000UL;
    Serial.println("lte at: released, modem held");
    return;
  }
  // Expired or otherwise unneeded hold: do not power the modem off under the next command.
  if (gOtaHold && gPhase == Phase::Idle && !lteOtaBusy() && gBench == BenchKind::None) {
    gOtaHold = true;
    gOtaHoldUntil = millis() + 180000UL;
  }
#else
  (void)0;
#endif
}
void lteBridgeLastBegin(const char* kind, const char* head) { lastBegin(kind, head); }
void lteBridgeLastAdd(const char* line) { lastBodyAdd(line); }
bool lteBridgeSaveCfg() { return saveCfg(); }
void lteBridgeShutdown() {
  gOtaHold = false;
  if (gPhase == Phase::Shutting) return;
  beginShutdown();
}
void lteBridgeHoldModem(uint32_t ms) {
  gOtaHold = true;
  gOtaHoldUntil = millis() + ms;
}
void lteBridgeClearHold() { gOtaHold = false; }
bool lteBridgeReply(char* reply, const char* s) { return putReply(reply, s); }
bool lteBridgeTlsVerify() { return gTlsVerify; }
bool lteBridgeCaMatch() { return gCaHave && tlsCaMatches(gCaLen, gCaXor); }
void lteBridgeCaNote(uint32_t len, uint16_t xor16) {
  gCaLen = len;
  gCaXor = xor16;
  gCaHave = true;
  if (!saveCfg()) Serial.println("lte tls: ca note not saved");
}
char* lteBridgeUrlBuf() { return gActiveUrl; }
size_t lteBridgeUrlCap() { return sizeof(gActiveUrl); }
uint8_t* lteBridgeCap() { return gCap; }
size_t lteBridgeCapCap() { return sizeof(gCap); }
#endif

#endif
