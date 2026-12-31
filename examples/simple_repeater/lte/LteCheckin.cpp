#include <Arduino.h>

#if defined(LTE_CHECKIN) && LTE_CHECKIN

#include "LteCheckin.h"
#include "GpsLoc.h"
#include "ClockSync.h"
#include "HttpRedirect.h"
#include "LteCfgText.h"
#include "EnrollWire.h"
#include "RemoteCmd.h"
#include "SimDetect.h"
#include "AtCmd.h"
#include "TlsSetup.h"
#include "ModemPolicy.h"
#include "PdpPolicy.h"
#include "PushWake.h"
#include "TlsSock.h"
#include "UdpProto.h"
#include "CliParse.h"
#include "ApnAuto.h"
#include "LteCliTable.h"
#include "SensorRead.h"
#include <nrf.h>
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
//   lat, lon  number  WGS84 degrees. precise: 6 decimals. coarse: 0.01 deg,
//                     half away from zero. hidden (lte.loc default): omitted,
//                     and loc_src / hdop / sats / age are omitted too.
//                     Omitted when there is no fix and policy is not hidden
//                     only for lat/lon; loc_src is then "none".
//   loc_hdop  number  1 decimal. Only after a fix taken this boot (not after reload).
//   loc_sats  number  same
//   loc_age_s number  seconds since that fix. Same: omitted until a new fix this boot.
//   loc_mesh  string  "coarse" | "off" (lte.gps.mesh). Always present.
//   loc_res   string  ok|moved|unchanged|nofix|poor|lowbatt|modem|off|aborted
//                     (omit if no auto-location run yet)
//   loc_req   string  "server" on a follow-up check-in answering a locate request
// Wake codes: 0 timer, 1 boot, 3 locate follow-up, 4 cloud-message UDP nudge.
// Code 2 is retired and is not sent. The portal stores wake as an integer.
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

// Check-in JSON adds the name, seq, and build. kCfgPath is text key=value.
static const char* kCfgPath = "/lte.cfg";
static const char* kPendPath = "/lte.pending";

static const uint32_t kBootDelayMs = 60000UL;
static const uint32_t kSessionMs = 180000UL;
static const int kMinInterval = 60;
static const int kMaxInterval = 604800;
// Failure ladder is lteNextBackoffMs: 5 min, then double, cap min(interval, 1 h).
// A denied enroll waits lteEnrollFailWaitMs (at least 1 h, never the 24 h heartbeat).
static const int kMaxPending = 4;
static const int kMaxAcks = 6;
static const char* kCfgTmp = "/lte.cfg.tmp";

// Compile-time override is for dev builds only. Shipping firmware always
// checks in at this origin. A stored url= line is discarded on load.
#ifndef LTE_DEFAULT_URL
#define LTE_DEFAULT_URL "https://lte-portal.mesh-utility.org"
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
#define LTE_DEFAULT_INTERVAL_SEC 86400
#endif
#ifndef LTE_MIN_BATT_MV
#define LTE_MIN_BATT_MV 3400
#endif

enum class Mode : uint8_t { Off, Periodic };
enum class Phase : uint8_t {
  Idle,
  Powering,
  Bringup,
  Checkin,
  Http,
  Shutting,
  Bench,
  Push
};
enum class Goal : uint8_t { None, Checkin, Maintain };
enum class BenchKind : uint8_t { None, Test, TestScan, Gps, At, Reset };
enum class GpsRunKind : uint8_t { Boot, Periodic, Locate };
enum class LocReq : uint8_t { None, Server };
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
  TlsWait,
  DnsPause,
  PdpDeact,
  PdpDeactWait,
  PdpAct,
  PdpActWait,
  PdpQ,
  PdpQWait,
  PdpReg,
  PdpRegWait,
  PdpAtt,
  PdpAttWait,
  PdpAttSet,
  PdpAttSetWait,
  PdpProbe,     // rebuild: AT+QIACT? before deciding QIDEACT+QIACT or QIACT alone
  PdpProbeWait,
  UserAt,      // portal "lte at": send the queued AT between the commands GET and the acks
  UserAtWait,
  PushClose,   // reopen the UDP listener after this session dropped the data context
  PushCloseWait,
  PushOpen,
  PushOpenWait
};

static Adafruit_LittleFS* gFs = nullptr;
static char gMeshVer[24] = FORK_VERSION;
static void (*gExec)(char* cmd, char* reply) = nullptr;

static char gUrl[120];
static char gId[40];
static char gToken[88];
static char gEnroll[68];
static char gApn[64];
// beta.3 APN auto-detect. gApn is the saved setting ("auto"/blank = detect from the ICCID prefix).
// gSessApn / the effective APN is what QICSGP is given. gNetApn is the APN the network assigned,
// read from the CGCONTRDP reply DNS already fetches (display only).
static char gEffApn[64];
static LteApnSrc gApnSrc = LTE_APN_MANUAL;
static char gNetApn[48];
static char gApnFlagSent[12];   // source last reported in a successful check-in ("" = none this boot)
static char gApnFlagCand[12];
// beta.3: SIM diagnostic fields (qi, ag, sf, fl) go out only while a SIM problem is open and once
// more on the first successful check-in after it clears. Later check-ins leave them out until a
// new SIM problem. Episodes are counted by gTrack.failCount (CME 13/14) plus SIM-not-ready states.
static uint16_t gSimDiagSeenFails = 0;   // failCount at the last successful check-in
static bool gSimDiagWasBad = false;      // SIM not ready at the last successful check-in
static bool gSimDiagPendClear = false;   // a problem happened; the after-clear report is still owed
static bool gSimDiagCandPend = false;
static uint16_t gSimDiagCandFails = 0;
static bool gSimDiagCandBad = false;
static LteLocPolicy gLocPol = LteLocPolicy::Precise;
static char gIccid[24];
static bool gDoEnroll = false;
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
static uint32_t gNextDue = 0;
static bool gBootWake = true;
static bool gForceCheckin = false;
static int gWakeCode = 0;
// UDP SERVICE listener on the registered modem. Default on. No eDRX, no
// AT+QSCLK, no RI pin, no DTR. lte.push only means "listen on this port".
static uint8_t gPushOn = 1;
#ifndef LTE_UDP_HOST
#define LTE_UDP_HOST "udp.mesh-utility.org"
#endif
#ifndef LTE_UDP_PORT
#define LTE_UDP_PORT 443
#endif
#ifndef LTE_UDP_ALT_PORT
#define LTE_UDP_ALT_PORT 4500
#endif
static uint8_t gUdpConsecFails = 0;
static bool gUdpTriedAltPort = false;
static uint32_t gUdpLatestOtaSeq = 0;
static const uint8_t kUdpFullResyncEvery = 16;   // full snapshot every 16 check-ins (4 h at 15 min)
static const uint8_t kUdpHttpFallbackAfter = 4;  // rare HTTPS fallback only after 4 consecutive UDP failures
static const char* kUdpCtrPath = "/lte_udp.ctr";
static uint8_t gUdpOn = 1;
static bool gUdpFallbackHttp = false;
static bool gUdpCtrLoaded = false;
static uint16_t gUdpEpoch = 0;
static uint32_t gUdpCtr = 0;
static uint16_t gUdpSentEpoch = 0;
static uint32_t gUdpSentCtr = 0;
static uint8_t gUdpSentOp = 0;
static uint8_t gUdpDgram[UDP_MAX_DGRAM];
static uint16_t gUdpDgramLen = 0;
static uint16_t gPushPort = PUSH_PORT_DEFAULT;
static uint8_t gPushUp = 0;
static uint8_t gPushWake = 0;
static uint8_t gPushReported = 0;
static uint8_t gPushUrcCfg = 0;
static uint8_t gPushNeedQird = 0;
static uint8_t gPushPendingWake = 0;
static uint8_t gPushCloseFirst = 0;
static int modemLink() {
  if (gModem.isReady()) return LTE_MODEM_IDLE;
  return gModem.isUp() ? LTE_MODEM_AT : LTE_MODEM_DOWN;
}
static uint8_t gPushYield = 0;
static int gPushStep = 0;
static uint32_t gPushRetry = 0;
static uint8_t gPushSessTries = 0;  // listener opens tried in this check-in (PUSH_SESSION_TRIES max)
static PushLimit gPushLim;

static bool gLoggedToken = false;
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
// Short cause of the last failed HTTP step ("http404", "url connect failed").
static char gHttpWhy[24];
static uint32_t gLastDoneMs = 0;
static bool gHaveCheckin = false;
static uint32_t gLastOkMs = 0;
static uint8_t gFailCount = 0;
static uint32_t gBackoffMs = 0;
// Fast SIM ladder is measured from boot, and restarted by any lte.* change.
static uint32_t gSimFastEpoch = 0;
static SimDetMode gSimDet = SIMDET_AUTO;
static bool gSimDetTried = false;
static bool gSimRebooted = false;
static bool gSimDetNote = false;
static bool gSnapReady = false;
static SimSnap gSnap;
static int gSimSub = 0;
static uint32_t gCpinT0 = 0;
static bool gCpinArmed = false;
static SimCpinKind gSimFailKind = SIM_CPIN_NONE;
static int gBenchSim = 0;
static bool gSawCsq = false;
static bool gSawReg = false;
static bool gSawOp = false;
static bool gLoggedCfg = false;
static bool gAborting = false;
static uint32_t gMaintainNext = 0;
static int gModemFault = 0;
static int gDidRecover = 0;
static int gLightSent = 0;
static mesh::MainBoard* gBoard = nullptr;

static BenchKind gBench = BenchKind::None;
static int gBenchStep = 0;
static int gBenchTries = 0;
static bool gAtPass = false;
static bool gCpinMissing = false;
static char gAtPending[AT_USER_MAX + 1];
static uint16_t gAtLen = 0;
static uint32_t gAtTimeoutMs = 10000;
static uint32_t gAtIdleMs = 600000;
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
static bool gGpsCutShort = false;  // user check-in asked an automatic GPS run to stop
static uint8_t gGpsRetryLeft = 3;
static char gGpsAutoSummary[96];
static LocRes gLocRes = LocRes::None;
static LocReq gLocReq = LocReq::None;
static LocReq gLocReqJson = LocReq::None;
static uint32_t gLocEndedMs = 0;
static bool gLocateWake = false;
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
static char gAtGateNote[80];
static bool gSimGateDone = false;
static uint32_t gSimGateT0 = 0;
static SimCpinParse gGateCpin;
static SimTrack gTrack;
static char gIccidNote[32];
static int gIccidTries = 0;
static int gSimCmdTries = 0;
static int gResetStep = 0;
static uint32_t gResetT0 = 0;
static int gResetCycled = 0;
static int gResetLeft = 0;
static int gResetProbing = 0;
static int gResetProbeOk = 0;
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
// Response buffer for the TLS job (status line, headers and body). OTA uses the same buffer.
static uint8_t gCap[2560];
static int gHops = 0;
static bool gUseAbs = false;
static bool gTlsVerify = true;
static uint32_t gCaLen = 0;
static uint16_t gCaXor = 0;
static bool gCaHave = false;
static TlsDrive gTls;
static bool gTlsSaw = false;
static int gCfgStep = 0;
static_assert(sizeof(gJson) + 400 <= sizeof(gHttp), "HTTP buffer must fit headers+JSON");
static HSub gHsub = HSub::Prep;
static uint16_t gCtxUpSeq = 0;       // pdpDeactSeq() when the current data context came up (kept across sessions)
static bool gCtxGoodValid = false;   // a check-in request worked on the current context
static uint32_t gCtxGoodMs = 0;      // when (lteCheckinStartReusesCtx)
static char gCtxApn[64];             // APN the current context was activated with
static bool gCtxKept = false;        // this session kept the context (no QIDEACT/QIACT at its start)
static uint16_t gPdpSeq0 = 0;     // BG77Modem::pdpDeactSeq() when this session's data context came up (TLS job: pdpdeact after it aborts DNS)
static uint8_t gPdpRebuilds = 0;  // data-context rebuilds this session (lteRebuildAllowed, max 2)
static uint8_t gPdpActTry = 0;
static uint32_t gOtaFollowAt = 0;     // last follow-up check-in after a failed update
static bool gOtaFollowHave = false;
static uint8_t gPdpRegWaits = 0;
static bool gPdpPrecheck = false;  // the pre-request registration check (not a rebuild yet)
static bool gRegChecked = false;   // once per HTTP job
static bool gPrepHold = false;     // a result handler went back to Prep: run the Prep checks, not prepHttp
static bool gDnsSettled = false;
// Check-in route: live UDP DNS to the network DNS servers, modem TCP socket, TLS on the nRF52.
static TlsSockJob gTlsJob;
static bool gTlsPending = false;
static uint8_t gTlsRetry = 0;
static bool startTlsJob();
static void tlsDeliver();
static uint8_t gDnsCount = 0;  // DNS retries this check-in (lookup retries, rebuilds, request retries)
static int gHttpPhase = 0; // 0 deferred, 1 status, 2 get, 3 acks, 4 done, 5 enroll
static bool gSkipPhase2 = false;

// Tracks static/semi-static v2 status fields already delivered to the portal this boot.
// Committed ONLY when Phase 1 POST /ingest/:id returns HTTP 200.
struct V2SentState {
  bool bootSent;
  uint8_t deltaCount;
  uint32_t uptimeS;
  uint16_t bvCv;
  uint8_t bp;
  uint16_t blCv;
  uint8_t csq;
  int16_t rsrp;
  int8_t rsrq;
  int8_t reg;
  bool haveRf;
  bool haveLoc;
  double lat;
  double lon;
  char locSrc[8];
  char locMesh[8];
  char locRes[12];
  char ota[72];
  UdpSensorPrev sensors[UDP_MAX_TRACKED_SENSORS];
  uint8_t sensorN;
  char op[40];
  char ip[24];
  char modemFw[40];
  char modemWord[16];
  char simState[16];
  char qs[16];
  char qd[16];
  int qi;
  char push[24];
  uint32_t interval;
  char iccid[24];
};
static V2SentState gV2Sent = {};
static V2SentState gV2Cand = {};
static int gHttpIndex = 0;
static bool gHttpOk = false;

struct Pend {
  char id[24];
  char cmd[80];
  char output[200];
};
static Pend gPend[kMaxPending];
static int gPendN = 0;

struct Ack {
  char id[24];
  char cmd[80];
  char output[200];
  char error[40];
};
static Ack gAcks[kMaxAcks];
static int gAckN = 0;

// Portal "cli lte at ..." commands from this check-in's GET. They run in the same
// session, after the GET and before the acks, while the TLS socket is closed, and
// their modem reply goes back on the ack. No later check-in is needed.
static const int kMaxUserAt = 2;
struct UserAt {
  char id[24];
  char cmd[80];
  char at[AT_USER_MAX + 1];
  uint16_t len;
  uint32_t ms;
};
static UserAt gUserAt[kMaxUserAt];
static int gUserAtN = 0;
static int gUserAtIdx = 0;

// After the clock check: numeric +CME error codes (the SIM-failure handling reads them).
// There is no modem SSL or HTTP setup: TLS runs on the nRF52 (TlsSock.cpp).
static const char* kHttpCfg[] = {
    "AT+CMEE=1",
};
static const int kHttpCfgN = 1;

// Set when this session wrote a result, so a failed finish never shows a stale one.
static bool gSessResult = false;

static void resultSet(const char* s) {
  gSessResult = true;
  strncpy(gLastResult, s, sizeof(gLastResult) - 1);
  gLastResult[sizeof(gLastResult) - 1] = 0;
}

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
static bool issueN(const char* cmd, uint16_t n, uint32_t timeoutMs);
static void crumbTouch(uint8_t where);
static void crumbAt(const char* cmd);
static void clearAtPending();
static bool retrySimQuery(const char* buf);
static void noteIccidFail(const char* buf);
static void resetPump(bool have, BG77Modem::Status st);
static bool saveCfg();
static bool enrollPending();
static bool urlUsable();
static bool sessionWanted();
static void failEnroll(const char* why, bool answered);
static void failHttp(const char* why);
static void stopLteSession();
static uint8_t currentModemReport();
static void onPortalGone();
static bool clearPortalCreds();
static void maybeWipeEnroll();
static bool commitEnroll(const char* id, const char* token);
static void httpFinished();
static void finishCheckin(bool ok);
static void startCheckinHot();
static void storeExactFix(const GpsFix& f, bool persist);
static void gpsAutoNote(LocRes res, const char* summary, const char* exactSummary = nullptr);
static void gpsAutoOnDone();
static bool startGpsAuto(GpsRunKind kind);
static void gpsScheduleAfterRun(bool failed);
static bool queueLocate(LocReq src, char* err, size_t errCap);
static const char* locResWord(LocRes r);
static void gpsApplyAcceptedFix();
static void gpsNoteNoFix();
static bool atAsksPosition(const char* cmd);
static void clearExactOverlay();
static void snapFromSession();
static void appendSimLast();
static void noteLteSettingChanged();

static bool configured() {
  if (!tokenReady()) return false;
  if (!validUrl(gUrl) || !validId(gId)) return false;
  if (strcmp(gId, "device-id") == 0) return false;
  return true;
}

// A usable enroll key with no real token. A stored token wins: the key is ignored.
static bool enrollPending() { return lteEnrollKeyOk(gEnroll) && !tokenReady(); }

// lte status enroll: pending (key, no token), enrolled (token), or none.
static const char* enrollStateWord() {
  if (tokenReady()) return "enrolled";
  if (enrollPending()) return "pending";
  return "none";
}

static bool urlUsable() {
  return validUrl(gUrl);
}

// Periodic check-in, or the first enroll, when mode is not off.
static bool sessionWanted() {
  if (gMode == Mode::Off) return false;
  if (configured()) return true;
  return enrollPending() && urlUsable();
}

// One word for `lte status` run= and every busy check. Ignores a stale gBench
// once the phase is Idle.
static const char* busyWord() {
#if defined(LTE_OTA) && LTE_OTA
  if (lteOtaBusy()) return "ota";
#endif
  if (gPhase == Phase::Shutting) return "shutdown";
#if defined(LTE_OTA) && LTE_OTA
  if (gOtaHold && gPhase == Phase::Idle) return "hold";
#endif
  if (gPhase == Phase::Idle) return "-";
  if (gPhase == Phase::Push) return "push";
  if (gGoal == Goal::Maintain) return "reg";
  if (gPhase == Phase::Bench || gPhase == Phase::Powering || gBench != BenchKind::None) {
    if (gBench == BenchKind::Test || gBench == BenchKind::TestScan) return "test";
    if (gBench == BenchKind::Gps) return "gps";
    if (gBench == BenchKind::At) return "at";
    if (gBench == BenchKind::Reset) return "reset";
    if (gPhase == Phase::Bench) return "at";
  }
  return "checkin";
}

static bool lteBusy() { return strcmp(busyWord(), "-") != 0; }

static uint32_t nextBackoffMs() { return lteNextBackoffMs(gInterval, gFailCount); }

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
    // Pending enroll, and the portal has not answered: 30s, 60s, 2 min, 5 min,
    // then every 5 min. A 404 or a bad enroll body is overwritten by failEnroll.
    // SIM missing / not ready / pin / puk / failure: 30 s, 60 s, 2 min, then
    // 5 min for the first hour after boot or an lte.* change. Never the 24 h
    // heartbeat. sim failure does not clear the enroll key or the token.
    // A pending enroll that failed for some other reason keeps its own ladder.
    int fast = simReasonIsFast(gLastResult);
    uint32_t age = (uint32_t)(now - gSimFastEpoch);
    uint32_t normal = nextBackoffMs();
    if (!fast && enrollPending()) normal = lteEnrollFastDelayMs(gFailCount);
    gBackoffMs = simRetryDelayMs(fast, age, gFailCount, normal);
    if (gFailCount < 250) gFailCount++;
    gNextDue = now + gBackoffMs;
  }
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

static void snapFromSession() {
  if (!gSnapReady) {
    simSnapInit(&gSnap);
    gSnapReady = true;
  }
  if (gSawReg) gSnap.cereg = gReg;
  // Same cache as telemetry ch110. Unknown (99) only until a valid CSQ/QCSQ.
  gSnap.csq = gCsq;
  if (gSawCsq) {
    gSnap.haveRf = gHaveRf ? 1 : 0;
    if (gHaveRf) {
      gSnap.rsrp = gRsrp;
      gSnap.rsrq = gRsrq;
    }
  }
  if (gSawOp && gOp[0]) snprintf(gSnap.op, sizeof(gSnap.op), "%s", gOp);
  if (gIccid[0] && !gSnap.iccid4[0]) {
    size_t n = strlen(gIccid);
    if (n >= 4) {
      memcpy(gSnap.iccid4, gIccid + (n - 4), 4);
      gSnap.iccid4[4] = 0;
    }
  }
}

static void appendSimLast() {
  snapFromSession();
  static char lines[280];
  if (simFormatLines(&gSnap, lines, sizeof(lines)) < 0) return;
  char* p = lines;
  while (*p) {
    char* nl = strchr(p, '\n');
    if (nl) *nl = 0;
    lastBodyAdd(p);
    if (!nl) break;
    p = nl + 1;
  }
  if (gSimDetNote) lastBodyAdd("SIM detect disabled; modem reboot needed");
  if (gIccidNote[0]) lastBodyAdd(gIccidNote);
  {
    char flap[96];
    if (simTrackFlapLine(&gTrack, millis(), flap, sizeof(flap)) > 0) {
      lastBodyAdd(flap);
      lastBodyAdd(simTrackHint());
    }
  }
  if (strcmp(gSnap.state, "not inserted") == 0) {
    char hint[180];
    if (simMissingUserLine(gSnap.cme, hint, sizeof(hint)) > 0) lastBodyAdd(hint);
  }
}

static void noteLteSettingChanged() {
  gSimFastEpoch = millis();
  if (!simReasonIsFast(gLastResult)) return;
  if (gPhase != Phase::Idle || !sessionWanted()) return;
  uint32_t d = simFastDelayMs(gFailCount);
  gBackoffMs = d;
  gNextDue = millis() + d;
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
  else if (gBench == BenchKind::Reset) copyClip(kind, sizeof(kind), "reset");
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
  if (ok) {
    if (!gUserCheckin) return;
    gUserCheckin = false;
    lastBegin("checkin", "checkin: ok");
    if (gIccidNote[0]) lastBodyAdd(gIccidNote);
    {
      char flap[96];
      if (simTrackFlapLine(&gTrack, millis(), flap, sizeof(flap)) > 0) {
        lastBodyAdd(flap);
        lastBodyAdd(simTrackHint());
      }
    }
    return;
  }
  // Automatic failures are visible on `lte last`, not only a user `lte checkin`.
  gUserCheckin = false;
  char b[96];
  const char* why = gLastResult[0] ? gLastResult : "fail";
  snprintf(b, sizeof(b), "checkin: FAIL %.48s", why);
  lastBegin("checkin", b);
  appendSimLast();
}

static void trimCopy(char* dst, size_t cap, const char* src) {
  while (*src == ' ') src++;
  copyClip(dst, cap, src);
  size_t n = strlen(dst);
  while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\r')) {
    dst[--n] = 0;
  }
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

static int battPct(uint16_t mv) {
  float v = mv / 1000.0f;
  if (v >= 4.15f) return 100;
  if (v <= 3.30f) return 0;
  int p = (int)((v - 3.30f) * 100.0f / 0.85f + 0.5f);
  if (p < 0) p = 0;
  if (p > 100) p = 100;
  return p;
}

static bool writeWhole(const char* path, const char* buf) {
  File f = gFs->open(path, FILE_O_WRITE);
  if (!f) return false;
  size_t n = strlen(buf);
  size_t w = f.write((const uint8_t*)buf, n);
  f.close();
  return w == n;
}

static bool saveCfg() {
  if (!gFs) return false;
  // Text key=value. No packed layout. Legacy sms_* and cmdpoll keys are not
  // written. url= is not written: the check-in origin is LTE_DEFAULT_URL.
  // mode is only off or periodic. An old mode=sms line loads as
  // periodic. enroll= is omitted when empty so a cleared key does not linger
  // as a blank.
  const char* mode = lteCfgModeName(gMode == Mode::Off ? LteCfgMode::Off : LteCfgMode::Periodic);
  static char buf[1920];
  int n = snprintf(buf, sizeof(buf),
                   "id=%s\ntoken=%s\napn=%s\ninterval=%lu\nminv=%u\nmode=%s\n"
                   "tls=%s\nca_len=%lu\nca_xor=%u\n"
                   "gps=%s\ngps_int=%lu\ngps_move=%lu\ngps_mesh=%s\ngps_grid=%lu\nclock_auto=%s\n"
                   "loc=%s\nsimdet=%s\n",
                   gId, gToken, gApn, (unsigned long)gInterval, (unsigned)gMinV, mode,
                   gTlsVerify ? "verify" : "off",
                   (unsigned long)(gCaHave ? gCaLen : 0), (unsigned)(gCaHave ? gCaXor : 0),
                   gGpsOn ? "on" : "off", (unsigned long)gGpsIntHours, (unsigned long)gGpsMoveM,
                   gGpsMesh == GpsMesh::Coarse ? "coarse" : "off", (unsigned long)gGpsGridM,
                   gClockAuto ? "on" : "off", lteLocName(gLocPol), simDetName(gSimDet));
  if (n < 0 || (size_t)n >= sizeof(buf)) return false;
  if (!gUdpOn) {
    int m = snprintf(buf + n, sizeof(buf) - (size_t)n, "udp=off\n");
    if (m < 0 || (size_t)m >= sizeof(buf) - (size_t)n) return false;
    n += m;
  }
  if (!gPushOn) {
    int m = snprintf(buf + n, sizeof(buf) - (size_t)n, "push=off\n");
    if (m < 0 || (size_t)m >= sizeof(buf) - (size_t)n) return false;
    n += m;
  }
  if (gPushPort != PUSH_PORT_DEFAULT) {
    int m = snprintf(buf + n, sizeof(buf) - (size_t)n, "push_port=%u\n", (unsigned)gPushPort);
    if (m < 0 || (size_t)m >= sizeof(buf) - (size_t)n) return false;
    n += m;
  }
  if (gEnroll[0]) {
    int m = snprintf(buf + n, sizeof(buf) - (size_t)n, "enroll=%s\n", gEnroll);
    if (m < 0 || (size_t)m >= sizeof(buf) - (size_t)n) return false;
    n += m;
  }
  if (gExactValid) {
    int m = snprintf(buf + n, sizeof(buf) - (size_t)n, "fix_lat=%.6f\nfix_lon=%.6f\n", gExactLat, gExactLon);
    if (m < 0 || (size_t)m >= sizeof(buf) - (size_t)n) return false;
  }
#if defined(LTE_OTA) && LTE_OTA
  lteOtaCfgAppend(buf, sizeof(buf));
#endif
  // One file open at a time. Write a temp, then rename over /lte.cfg (LittleFS
  // replace). Power loss before the rename leaves the previous file.
  gFs->remove(kCfgTmp);
  if (writeWhole(kCfgTmp, buf)) {
    if (gFs->rename(kCfgTmp, kCfgPath)) return true;
    gFs->remove(kCfgPath);
    if (gFs->rename(kCfgTmp, kCfgPath)) return true;
  }
  gFs->remove(kCfgTmp);
  gFs->remove(kCfgPath);
  return writeWhole(kCfgPath, buf);
}

// Read /lte.cfg into buf. Caller must not hold another file open, and must not
// call this while saveCfg's buffer is still on the stack.
static bool readCfgBuf(char* buf, size_t cap) {
  if (!gFs || !buf || cap < 2 || !gFs->exists(kCfgPath)) return false;
  File f = gFs->open(kCfgPath, FILE_O_READ);
  if (!f) return false;
  size_t n = 0;
  while (f.available() && n + 1 < cap) buf[n++] = (char)f.read();
  f.close();
  buf[n] = 0;
  return true;
}

static bool cfgFileHas(const char* key, const char* val) {
  if (!key || !val) return false;
  static char buf[1920];
  if (!readCfgBuf(buf, sizeof(buf))) return false;
  char* save = nullptr;
  for (char* line = strtok_r(buf, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
    lteCfgStripCr(line);
    char* eq = strchr(line, '=');
    if (!eq) continue;
    *eq = 0;
    if (strcmp(line, key) == 0 && strcmp(eq + 1, val) == 0) return true;
  }
  return false;
}

static bool cfgHasKey(const char* key) {
  if (!key) return false;
  static char buf[1920];
  if (!readCfgBuf(buf, sizeof(buf))) return false;
  char* save = nullptr;
  for (char* line = strtok_r(buf, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
    lteCfgStripCr(line);
    char* eq = strchr(line, '=');
    if (!eq) continue;
    *eq = 0;
    if (strcmp(line, key) == 0) return true;
  }
  return false;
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
  gEnroll[0] = 0;
  gLocPol = LteLocPolicy::Precise;
  gSimDet = SIMDET_AUTO;
  gPushOn = 1;
  gPushPort = PUSH_PORT_DEFAULT;
  gUdpOn = 1;
#if defined(LTE_OTA) && LTE_OTA
  lteOtaApplyDefaults();
#endif
}

static void loadCfg() {
  applyDefaults();
  bool sawFixLat = false;
  bool sawFixLon = false;
  if (!gFs) return;
  if (!gFs->exists(kCfgPath) && gFs->exists(kCfgTmp)) {
    // saveCfg's fallback removes /lte.cfg before renaming the temp; a crash in that gap leaves only the temp.
    Serial.println("lte: /lte.cfg missing, recovering from /lte.cfg.tmp");
    gFs->rename(kCfgTmp, kCfgPath);
  }
  if (!gFs->exists(kCfgPath)) return;
  File f = gFs->open(kCfgPath, FILE_O_READ);
  if (!f) return;
  static char buf[1920];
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
    if (strcmp(line, "url") == 0) {
      // Parsed and discarded. gUrl stays LTE_DEFAULT_URL from applyDefaults().
    } else if (strcmp(line, "id") == 0) copyClip(gId, sizeof(gId), v);
    else if (strcmp(line, "token") == 0) copyClip(gToken, sizeof(gToken), v);
    else if (strcmp(line, "enroll") == 0) {
      copyClip(gEnroll, sizeof(gEnroll), v);
      lteCfgStripCr(gEnroll);
    } else if (lteCfgLegacyCmdPollKey(line)) {
      // retired fast command poll. Ignore. Dropped on the next save.
    } else if (strcmp(line, "loc") == 0) {
      char tmp[16];
      copyClip(tmp, sizeof(tmp), v);
      lteCfgStripCr(tmp);
      LteLocPolicy pol = LteLocPolicy::Precise;
      lteLocParse(tmp, &pol);
      gLocPol = pol;
    }
    else if (strcmp(line, "apn") == 0) copyClip(gApn, sizeof(gApn), v);
    else if (strcmp(line, "interval") == 0) gInterval = (uint32_t)strtoul(v, nullptr, 10);
    else if (strcmp(line, "udp") == 0) {
      char tmp[8];
      copyClip(tmp, sizeof(tmp), v);
      lteCfgStripCr(tmp);
      int on = 1;
      if (pushParseOn(tmp, &on)) gUdpOn = (uint8_t)on;
    }
    else if (strcmp(line, "push") == 0) {
      char tmp[8];
      copyClip(tmp, sizeof(tmp), v);
      lteCfgStripCr(tmp);
      int on = 1;
      if (pushParseOn(tmp, &on)) gPushOn = (uint8_t)on;
    } else if (strcmp(line, "push_port") == 0) {
      char tmp[8];
      copyClip(tmp, sizeof(tmp), v);
      lteCfgStripCr(tmp);
      uint16_t port = 0;
      if (pushParsePort(tmp, &port)) gPushPort = port;
    }
    else if (strcmp(line, "minv") == 0) gMinV = (uint16_t)strtoul(v, nullptr, 10);
    else if (strcmp(line, "mode") == 0) {
      // mode=sms is a retired text-message mode. Load it as periodic.
      gMode = (lteCfgModeFromText(v) == LteCfgMode::Off) ? Mode::Off : Mode::Periodic;
    } else if (lteCfgLegacySmsKey(line)) {
      // sms_allow, sms_pass, sms_key, sms_ctr: ignore. Do not hand them to OTA.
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
    } else if (strcmp(line, "dns_ip") == 0) {
      // Legacy key from test builds (cached portal IP). Ignored; the next save drops it.
    } else if (strcmp(line, "gps_mesh") == 0) {
      if (strcmp(v, "off") == 0) gGpsMesh = GpsMesh::Off;
      else if (strcmp(v, "coarse") == 0) gGpsMesh = GpsMesh::Coarse;
    } else if (strcmp(line, "simdet") == 0) {
      char tmp[8];
      copyClip(tmp, sizeof(tmp), v);
      lteCfgStripCr(tmp);
      SimDetMode mode = SIMDET_AUTO;
      if (simDetParse(tmp, &mode)) gSimDet = mode;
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
    char line[330];
    for (char* p = gPend[i].output; *p; p++) {
      if (*p == '\t' || *p == '\r' || *p == '\n') *p = ' ';
    }
    char cmdDisk[80];
    const char* mark = strstr(gPend[i].cmd, "lte.token ");
    if (!mark) copyClip(cmdDisk, sizeof(cmdDisk), gPend[i].cmd);
    else {
      size_t pre = (size_t)(mark - gPend[i].cmd) + 10; // through "lte.token "
      const char* val = gPend[i].cmd + pre;
      size_t vn = strlen(val);
      if (pre >= sizeof(cmdDisk)) pre = sizeof(cmdDisk) - 1;
      memcpy(cmdDisk, gPend[i].cmd, pre);
      size_t n = pre;
      if (n + 2 < sizeof(cmdDisk)) {
        cmdDisk[n++] = '.';
        cmdDisk[n++] = '.';
      }
      if (vn >= 4 && n + 4 < sizeof(cmdDisk)) {
        memcpy(cmdDisk + n, val + (vn - 4), 4);
        n += 4;
      }
      cmdDisk[n] = 0;
    }
    snprintf(line, sizeof(line), "%s\t%s\t%s\n", gPend[i].id, cmdDisk, gPend[i].output);
    f.write((const uint8_t*)line, strlen(line));
  }
  f.close();
}

static void loadPending() {
  gPendN = 0;
  if (!gFs || !gFs->exists(kPendPath)) return;
  File f = gFs->open(kPendPath, FILE_O_READ);
  if (!f) return;
  static char buf[1100];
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

static void clearAtPending() {
  gAtPending[0] = 0;
  gAtLen = 0;
}

static bool issueN(const char* cmd, uint16_t n, uint32_t timeoutMs) {
  crumbAt(cmd);
  if (!gModem.startAtN(cmd, n, timeoutMs)) return false;
  gAwait = true;
  return true;
}

static bool issue(const char* cmd, uint32_t timeoutMs) {
  if (!cmd || !cmd[0]) return false;
  return issueN(cmd, (uint16_t)strlen(cmd), timeoutMs);
}

static bool issueUrc(const char* cmd, uint32_t timeoutMs, const char* urc) {
  crumbAt(cmd);
  if (!gModem.startAtUrc(cmd, timeoutMs, urc)) return false;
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

static bool simDiagBadNow() {
  const char* st = gSnap.state;
  if (!st || !st[0]) return false;
  return strcmp(st, "ready") != 0 && strcmp(st, "unknown") != 0;
}

// Decide whether this check-in carries the SIM diagnostic fields, and remember what a
// successful send would commit.
static bool simDiagDue() {
  snapFromSession();
  const bool bad = simDiagBadNow() || gTrack.failOpen || gTrack.flap;
  bool pend = gSimDiagPendClear;
  if (gTrack.failCount > gSimDiagSeenFails) pend = true;   // new CME 13/14 episode
  if (bad && !gSimDiagWasBad) pend = true;                 // SIM went not ready / missing / PIN
  const bool due = bad || pend;
  gSimDiagCandPend = bad ? true : false;  // still open: the after-clear report is still owed
  gSimDiagCandFails = gTrack.failCount;
  gSimDiagCandBad = simDiagBadNow();
  return due;
}

static void simDiagCommit() {
  gSimDiagPendClear = gSimDiagCandPend;
  gSimDiagSeenFails = gSimDiagCandFails;
  gSimDiagWasBad = gSimDiagCandBad;
}

// USB-only line for "lte status": the APN in use, where it came from, and the saved setting.
static const char* effApn();
static void printApnStatus() {
  const char* apn = effApn();
  Serial.print("  apn: ");
  if (gApnSrc == LTE_APN_NETWORK) {
    Serial.print(gNetApn[0] ? gNetApn : "(network-assigned)");
  } else {
    Serial.print(apn[0] ? apn : "(empty)");
  }
  Serial.print("  src=");
  Serial.print(lteApnSrcName(gApnSrc));
  Serial.print("  set=");
  Serial.println(gApn[0] ? gApn : "(unset)");
}


// APN to configure now, from the saved setting and the cached ICCID.
static const char* effApn() {
  gApnSrc = lteApnResolve(gApn, gIccid, gEffApn, sizeof(gEffApn));
  return gEffApn;
}

// Source flag for the check-in: "manual", "iccid" or "network".
static const char* apnSrcFlag() {
  effApn();
  return lteApnSrcName(gApnSrc);
}

// True when the compact apn=<source> flag should go in this check-in: first successful
// check-in after boot, or the source changed since the last reported one.
static bool apnFlagDue() {
  return gApnFlagSent[0] == 0 || strcmp(gApnFlagSent, apnSrcFlag()) != 0;
}

static void copySess() {
  copyClip(gSessUrl, sizeof(gSessUrl), gUrl);
  size_t n = strlen(gSessUrl);
  if (n > 9 && gSessUrl[n - 1] == '/') gSessUrl[n - 1] = 0;
  copyClip(gSessId, sizeof(gSessId), gId);
  copyClip(gSessToken, sizeof(gSessToken), gToken);
  copyClip(gSessApn, sizeof(gSessApn), effApn());
  hostFromUrl(gSessUrl);
}

// End the session and leave the modem up. GNSS bias goes low. A board reboot
// or power-off still runs, without powering the BG77 down first: the next
// boot probes AT so a PWRKEY pulse does not toggle a live module off.
static void endSessionStay() {
  gDoEnroll = false;
  gModem.setGnssBias(false);
#if FORK_MODEM_LIGHT_SLEEP
  gModem.enableRiWake(true);
#else
  gModem.enableRiWake(false);
#endif
  if (!gModem.isReady()) {
    gReg = -1;
    gSawReg = false;
    if (!gMaintainNext) {
      uint32_t t = millis() + MODEM_POWER_RETRY_MS;
      gMaintainNext = t ? t : 1;
    }
  }
  if (gBench == BenchKind::Test || gBench == BenchKind::TestScan) {
    Serial.println("lte: modem stays on");
    char sum[140];
    snprintf(sum, sizeof(sum), "lte test: %s AT=%s IMEI=%s FW=%s", gAtPass ? "PASS" : "FAIL",
             gAtPass ? "yes" : "no", gImei[0] ? gImei : "(none)", gModemFw[0] ? gModemFw : "(none)");
    Serial.println(sum);
    if (!gAborting) {
      char head[96];
      snprintf(head, sizeof(head), "test: %.4s IMEI=%.17s FW=%.40s", gAtPass ? "PASS" : "FAIL",
               gImei[0] ? gImei : "(none)", gModemFw[0] ? gModemFw : "(none)");
      lastSetHead("%s", head);
    }
  }
  if (gGpsAuto) gpsAutoOnDone();
  gAborting = false;
  gBench = BenchKind::None;
  clearAtPending();
  gAwait = false;
  gPhase = Phase::Idle;
  gGoal = Goal::None;
  bool reboot = gReboot;
  bool poff = gPowerOff;
  gReboot = false;
  gPowerOff = false;
  if (reboot && gBoard) gBoard->reboot();
  if (poff && gBoard) gBoard->powerOff();
}

// Drop the portal enroll key, device id, and token. Every other RAM setting stays.
// saveCfg rewrites /lte.cfg from that RAM, so url, apn, interval, mode, gps, and
// the rest are written back. Identity and non-LTE flash settings are not touched.
static bool clearPortalCreds() {
  gEnroll[0] = 0;
  copyClip(gId, sizeof(gId), LTE_DEFAULT_ID);
  copyClip(gToken, sizeof(gToken), LTE_DEFAULT_TOKEN);
  gDoEnroll = false;
  gLoggedCfg = false;
  gLoggedToken = false;
  return saveCfg();
}

// Stop a check-in or bench. The modem stays registered. An in-progress
// OTA/flash is aborted by the OTA path.
static void stopLteSession() {
  gForceCheckin = false;
  clearAtPending();
#if defined(LTE_OTA) && LTE_OTA
  if (lteOtaBusy()) {
    lteOtaRequestAbort();
    return;
  }
  gOtaHold = false;
#endif
  if (gPhase == Phase::Idle && gBench == BenchKind::None && gGoal == Goal::None) return;
  gAborting = true;
  gGpsAuto = false;
  endSessionStay();
}

// HTTP 410 on ingest or commands: the portal removed this device. Same end state
// as `lte unenroll`, with no retry and no backoff storm.
static void onPortalGone() {
  Serial.println("lte: removed from portal, credentials cleared");
  if (!clearPortalCreds()) Serial.println("lte: unenroll save failed");
  resultSet("removed from portal");
  lastBegin("checkin", "checkin: FAIL removed from portal");
  gUserCheckin = false;
  gBootWake = false;
  gForceCheckin = false;
  gFailCount = 0;
  gBackoffMs = 0;
  gNextDue = millis() + gInterval * 1000UL;
  gGoal = Goal::None;
  stopLteSession();
}

static void schedulePowerRetry() {
  uint32_t t = millis() + MODEM_POWER_RETRY_MS;
  gMaintainNext = t ? t : 1;
  gModemFault = 1;
}

static void failSession(const char* why) {
  if (gPhase == Phase::Idle && gGoal == Goal::None) return;
  Serial.print("lte fail: ");
  Serial.println(why);
  resultSet(why);
  bool checkin = (gGoal == Goal::Checkin);
  bool maintain = (gGoal == Goal::Maintain);
  if (checkin) {
    noteAttemptDone(false);
    // Retry the check-in on the backoff first. Boot GPS only after 3 failures.
    if (gGpsWaitBoot && lteBootGpsAfterCheckin(false, gFailCount)) {
      gGpsWaitBoot = false;
      gGpsNextMs = millis();
    }
  }
  int noAt = (why && strcmp(why, "no AT") == 0) ? 1 : 0;
  // A silent UART must not keep the previous CEREG. One recover, then Error.
  if (noAt) {
    gSawReg = false;
    gReg = -1;
  }
  if (noAt && !gDidRecover && modemNextAfterNoAt(0) == MODEM_NEXT_RECOVER) {
    gDidRecover = 1;
    schedulePowerRetry();
    Serial.println("lte: no AT, power cycle");
    gModem.startRecoverCycle();
    gPhase = Phase::Powering;
    gGoal = maintain || checkin ? gGoal : Goal::Maintain;
    if (gGoal == Goal::None) gGoal = Goal::Maintain;
    gSessionT0 = millis();
    gAwait = false;
    return;
  }
  if (!gModem.isReady() || noAt) schedulePowerRetry();
  else if (maintain && gReg != 1 && gReg != 5) schedulePowerRetry();
  gGoal = Goal::None;
  if (modemNextAfterSession() == MODEM_NEXT_STAY) endSessionStay();
}

static void sessionCommon(Goal goal) {
  copySess();
  gGoal = goal;
  gDoEnroll = (goal == Goal::Checkin) && enrollPending() && urlUsable();
  gSessionT0 = millis();
  gPdpSeq0 = gModem.pdpDeactSeq();
  gCtxKept = false;
  gPushSessTries = 0;
  gHaveRf = false;
  gReg = -1;
  gOp[0] = 0;
  gIp[0] = 0;
  gStep = 0;
  gAtTries = 0;
  gAwait = false;
  gSimRebooted = false;
  gCpinArmed = false;
  gSimSub = 0;
  gSimFailKind = SIM_CPIN_NONE;
  gBenchSim = 0;
  gSawCsq = false;
  gSawReg = false;
  gSawOp = false;
  gSimCmdTries = 0;
  gIccidTries = 0;
  gDidRecover = 0;
  gLightSent = 0;
  gSessResult = false;
}

static void startPower(Goal goal) {
  sessionCommon(goal);
  gModemFw[0] = 0;
  Serial.println(goal == Goal::Checkin ? "lte: check-in power on" : "lte: modem power on");
  if (!gModem.startPowerOn()) {
    failSession("power on rejected");
    return;
  }
  gPhase = Phase::Powering;
}

// Modem is already Ready. Do not pulse PWRKEY. Re-probe CPIN, then CEREG,
// then PDP, before TLS or HTTP.
static void startCheckinHot() {
  sessionCommon(Goal::Checkin);
  gStep = 3;
  gPhase = Phase::Bringup;
  Serial.println("lte: check-in (modem already on)");
}

// Bring the already-on modem back to CEREG registered. No HTTP.
static void startMaintainHot() {
  sessionCommon(Goal::Maintain);
  gStep = 0;
  gMaintainNext = 0;
  gPhase = Phase::Bringup;
  Serial.println("lte: register (modem already on)");
}

static void logLast4(const char* label, const char* secret) {
  char tail[5];
  tail[0] = 0;
  if (secret) {
    size_t n = strlen(secret);
    if (n >= 4) {
      memcpy(tail, secret + (n - 4), 4);
      tail[4] = 0;
    }
  }
  Serial.print(label);
  Serial.println(tail);
}

// Write id+token, read them back, and only then clear the enroll key.
// A crash before the first rename leaves the old file. A crash after the
// verified write but before the key is cleared leaves id+token and the key;
// the key is ignored while a token exists and wiped on the next good check-in.
static bool commitEnroll(const char* id, const char* token) {
  if (!id || !token || !lteDeviceIdOk(id) || !lteToken43(token)) return false;
  char oldId[40];
  char oldTok[88];
  copyClip(oldId, sizeof(oldId), gId);
  copyClip(oldTok, sizeof(oldTok), gToken);
  copyClip(gId, sizeof(gId), id);
  copyClip(gToken, sizeof(gToken), token);
  if (!saveCfg()) {
    copyClip(gId, sizeof(gId), oldId);
    copyClip(gToken, sizeof(gToken), oldTok);
    return false;
  }
  bool ok = cfgFileHas("id", id) && cfgFileHas("token", token);
  if (!ok) {
    loadCfg();
    ok = (strcmp(gId, id) == 0 && strcmp(gToken, token) == 0);
  }
  if (!ok) return false;
  gEnroll[0] = 0;
  if (!saveCfg() || cfgHasKey("enroll")) {
    loadCfg();
    if (!(strcmp(gId, id) == 0 && strcmp(gToken, token) == 0)) return false;
    Serial.println("lte enroll: key clear pending");
    return true;
  }
  Serial.println("lte enroll: key cleared");
  return true;
}

static void maybeWipeEnroll() {
  if (!gEnroll[0] || !tokenReady()) return;
  gEnroll[0] = 0;
  if (!saveCfg() || cfgHasKey("enroll")) Serial.println("lte enroll: key clear pending");
  else Serial.println("lte enroll: key cleared");
}

static void fillHw(char out[17]) {
  uint32_t a = NRF_FICR->DEVICEID[0];
  uint32_t b = NRF_FICR->DEVICEID[1];
  uint8_t raw[8];
  raw[0] = (uint8_t)a;
  raw[1] = (uint8_t)(a >> 8);
  raw[2] = (uint8_t)(a >> 16);
  raw[3] = (uint8_t)(a >> 24);
  raw[4] = (uint8_t)b;
  raw[5] = (uint8_t)(b >> 8);
  raw[6] = (uint8_t)(b >> 16);
  raw[7] = (uint8_t)(b >> 24);
  lteHwId(raw, out);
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

// Cheap guard: strings closed, braces balanced, ends with }. A body that fails is never posted.
static bool jsonShapeOk(const char* j) {
  bool inStr = false, esc = false;
  int depth = 0;
  size_t n = strlen(j);
  for (size_t i = 0; i < n; i++) {
    char c = j[i];
    if (inStr) {
      if (esc) esc = false;
      else if (c == '\\') esc = true;
      else if (c == '"') inStr = false;
    } else if (c == '"') inStr = true;
    else if (c == '{') depth++;
    else if (c == '}') depth--;
  }
  return !inStr && depth == 0 && n > 1 && j[n - 1] == '}';
}

static bool buildStatusJson() {
  size_t u = 0;
  gJson[0] = 0;
  gV2Cand = gV2Sent;
  const bool full = !gV2Sent.bootSent;
  char num[64];
  if (!jbAdd(gJson, sizeof(gJson), &u, "{\"v\":2")) return false;
  if (full) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"vr\":\"")) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, FORK_VERSION)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\",\"b\":\"")) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, FORK_BUILD_ID)) return false;
    snprintf(num, sizeof(num), "\",\"sq\":%lu", (unsigned long)FW_OTA_SEQ);
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  snprintf(num, sizeof(num), ",\"u\":%lu,\"w\":%d", (unsigned long)(millis() / 1000UL), gWakeCode);
  if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  if (gIdleMv > 0) {
    snprintf(num, sizeof(num), ",\"bv\":%u.%02u,\"bp\":%d",
             (unsigned)(gIdleMv / 1000), (unsigned)((gIdleMv % 1000) / 10), battPct(gIdleMv));
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  if (gLoadMv > 0) {
    snprintf(num, sizeof(num), ",\"bl\":%u.%02u",
             (unsigned)(gLoadMv / 1000), (unsigned)((gLoadMv % 1000) / 10));
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  snprintf(num, sizeof(num), ",\"c\":%d", gCsq);
  if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  if (gHaveRf) {
    snprintf(num, sizeof(num), ",\"rp\":%d,\"rq\":%d", gRsrp, gRsrq);
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  if (gReg >= 0) {
    snprintf(num, sizeof(num), ",\"r\":%d", gReg);
    if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
  }
  if (gOp[0] && (full || strcmp(gOp, gV2Sent.op) != 0)) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"o\":\"")) return false;
    if (!appendEsc(gJson, sizeof(gJson), &u, gOp)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
    copyClip(gV2Cand.op, sizeof(gV2Cand.op), gOp);
  }
  if (gIp[0] && (full || strcmp(gIp, gV2Sent.ip) != 0)) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"ip\":\"")) return false;
    if (!appendEsc(gJson, sizeof(gJson), &u, gIp)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
    copyClip(gV2Cand.ip, sizeof(gV2Cand.ip), gIp);
  }
  if (gModemFw[0] && (full || strcmp(gModemFw, gV2Sent.modemFw) != 0)) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"mf\":\"")) return false;
    if (!appendEsc(gJson, sizeof(gJson), &u, gModemFw)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
    copyClip(gV2Cand.modemFw, sizeof(gV2Cand.modemFw), gModemFw);
  }
  {
    const char* mw = modemReportWord(currentModemReport());
    if (full || strcmp(mw, gV2Sent.modemWord) != 0) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"md\":\"")) return false;
      if (!jbAdd(gJson, sizeof(gJson), &u, mw)) return false;
      if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
      copyClip(gV2Cand.modemWord, sizeof(gV2Cand.modemWord), mw);
    }
  }
  // Diagnostic fields that replace the redundant beta.5 "msg" string
  {
    snapFromSession();
    const char* simSt = gSnap.state[0] ? gSnap.state : "unknown";
    if (full || strcmp(simSt, gV2Sent.simState) != 0) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"ss\":\"")) return false;
      if (!appendEsc(gJson, sizeof(gJson), &u, simSt)) return false;
      if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
      copyClip(gV2Cand.simState, sizeof(gV2Cand.simState), simSt);
    }
    const char* resW = lteMsgResultWord(gSessResult, gLastResult);
    if (!resW || !resW[0]) resW = "boot";
    if (full || strcmp(resW, "ok") != 0) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"rs\":\"")) return false;
      if (!appendEsc(gJson, sizeof(gJson), &u, resW)) return false;
      if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
    }
    if (gSnap.cme >= 0) {
      snprintf(num, sizeof(num), ",\"cm\":%d", gSnap.cme);
      if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
    }
    if (gSnap.statEn >= 0) {
      char qs[16];
      snprintf(qs, sizeof(qs), "%d,%d", gSnap.statEn, gSnap.statIns);
      if (full || strcmp(qs, gV2Sent.qs) != 0) {
        snprintf(num, sizeof(num), ",\"qs\":\"%s\"", qs);
        if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
        copyClip(gV2Cand.qs, sizeof(gV2Cand.qs), qs);
      }
    }
    if (gSnap.detEn >= 0) {
      char qd[16];
      snprintf(qd, sizeof(qd), "%d,%d", gSnap.detEn, gSnap.detLvl);
      if (full || strcmp(qd, gV2Sent.qd) != 0) {
        snprintf(num, sizeof(num), ",\"qd\":\"%s\"", qd);
        if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
        copyClip(gV2Cand.qd, sizeof(gV2Cand.qd), qd);
      }
    }
    const bool simDiag = simDiagDue();
    if (simDiag && gSnap.qini >= 0 && (full || gSnap.qini != gV2Sent.qi)) {
      snprintf(num, sizeof(num), ",\"qi\":%d", gSnap.qini);
      if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
      gV2Cand.qi = gSnap.qini;
    }
    uint32_t nowMs = millis();
    if (simDiag && gTrack.lastReadyMs && nowMs >= gTrack.lastReadyMs) {
      snprintf(num, sizeof(num), ",\"ag\":%lu", (unsigned long)((nowMs - gTrack.lastReadyMs) / 1000UL));
      if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
    }
    if (simDiag) {
      snprintf(num, sizeof(num), ",\"sf\":%u", (unsigned)gTrack.failCount);
      if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
    }
    if (simDiag && gTrack.flap && gTrack.cme >= 0) {
      snprintf(num, sizeof(num), ",\"fl\":%d", gTrack.cme);
      if (!jbAdd(gJson, sizeof(gJson), &u, num)) return false;
    }
  }
  {
    double lat = 0, lon = 0;
    const char* src = nullptr;
    bool fresh = false;
    if (gExactValid && gpsCoordValid(gExactLat, gExactLon)) {
      lat = gExactLat;
      lon = gExactLon;
      src = "gps";
      fresh = gExactFresh;
    } else if (gGetStored && gGetStored(&lat, &lon) && gpsCoordValid(lat, lon)) {
      src = "manual";
    }
    if (gLocPol != LteLocPolicy::Hidden) {
      if (!src) {
        if (!jbAdd(gJson, sizeof(gJson), &u, ",\"ls\":\"none\"")) return false;
      } else {
        char piece[96];
        snprintf(piece, sizeof(piece), ",\"ls\":\"%s\"", src);
        if (!jbAdd(gJson, sizeof(gJson), &u, piece)) return false;
        char frag[80];
        if (lteLocCoordJsonV2(gLocPol, lat, lon, frag, sizeof(frag)) < 0) return false;
        if (!jbAdd(gJson, sizeof(gJson), &u, ",")) return false;
        if (!jbAdd(gJson, sizeof(gJson), &u, frag)) return false;
        if (gLocPol == LteLocPolicy::Precise && fresh) {
          snprintf(piece, sizeof(piece), ",\"lh\":%.1f,\"lt\":%d,\"lg\":%lu",
                   (double)gExactHdop, gExactSats, (unsigned long)((millis() - gExactMs) / 1000UL));
          if (!jbAdd(gJson, sizeof(gJson), &u, piece)) return false;
        }
      }
    }
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"lm\":\"")) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, gGpsMesh == GpsMesh::Coarse ? "coarse" : "off")) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
    const char* res = locResWord(gLocRes);
    if (res) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"lr\":\"")) return false;
      if (!jbAdd(gJson, sizeof(gJson), &u, res)) return false;
      if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
    }
    if (gLocReqJson == LocReq::Server) {
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"lq\":\"server\"")) return false;
      gLocReqJson = LocReq::None;
    }
  }
  // Inline local environmental/power sensors ("sn") via the same read-only "sensors read" path (never GPS).
  if (gExec) {
    char scmd[16];
    memcpy(scmd, "sensors read", 13);
    char sbuf[180];
    sbuf[0] = 0;
    gExec(scmd, sbuf);
    char snJson[220];
    if (sensorReadToCompactJson(sbuf, snJson, sizeof(snJson)) > 0) {
      size_t m0 = u;
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"sn\":") || !jbAdd(gJson, sizeof(gJson), &u, snJson) ||
          u + 80 >= sizeof(gJson)) {
        u = m0;
        gJson[u] = 0;
      }
    }
  }
#if defined(LTE_OTA) && LTE_OTA
  {
    char ot[72];
    if (lteOtaReportText(ot, sizeof(ot)) > 0) {
      size_t m0 = u;
      if (!jbAdd(gJson, sizeof(gJson), &u, ",\"ot\":\"") || !appendEsc(gJson, sizeof(gJson), &u, ot) ||
          !jbAdd(gJson, sizeof(gJson), &u, "\"") || u + 64 >= sizeof(gJson)) {
        u = m0;
        gJson[u] = 0;
      }
    }
  }
#endif
  if (gDnsCount) {
    size_t m0 = u;
    char dn[32];
    snprintf(dn, sizeof(dn), ",\"dn\":%u", (unsigned)gDnsCount);
    if (!jbAdd(gJson, sizeof(gJson), &u, dn) || u + 64 >= sizeof(gJson)) {
      u = m0;
      gJson[u] = 0;
    }
  }
  {
    size_t mark = u;
    char extra[48];
    char pfield[24];
    if (pushStatusField(pfield, sizeof(pfield), gPushUp ? 1 : 0, gPushPort) > 0 &&
        (full || strcmp(pfield, gV2Sent.push) != 0)) {
      snprintf(extra, sizeof(extra), ",\"p\":\"%s\"", pfield);
      if (!jbAdd(gJson, sizeof(gJson), &u, extra) || u + 1 >= sizeof(gJson)) {
        u = mark;
        gJson[u] = 0;
      } else {
        copyClip(gV2Cand.push, sizeof(gV2Cand.push), pfield);
      }
    }
    gPushReported = gPushUp;
    if (full || gInterval != gV2Sent.interval) {
      mark = u;
      snprintf(extra, sizeof(extra), ",\"i\":%lu", (unsigned long)gInterval);
      if (!jbAdd(gJson, sizeof(gJson), &u, extra) || u + 1 >= sizeof(gJson)) {
        u = mark;
        gJson[u] = 0;
      } else {
        gV2Cand.interval = gInterval;
      }
    }
    if (gIccid[0] && (full || strcmp(gIccid, gV2Sent.iccid) != 0)) {
      mark = u;
      snprintf(extra, sizeof(extra), ",\"ic\":\"%s\"", gIccid);
      if (!jbAdd(gJson, sizeof(gJson), &u, extra) || u + 1 >= sizeof(gJson)) {
        u = mark;
        gJson[u] = 0;
      } else {
        copyClip(gV2Cand.iccid, sizeof(gV2Cand.iccid), gIccid);
      }
    }
  }
  // beta.3: compact APN source flag, first successful check-in after boot or when it changed.
  gApnFlagCand[0] = 0;
  if (apnFlagDue()) {
    char extra[24];
    snprintf(extra, sizeof(extra), ",\"apn\":\"%s\"", apnSrcFlag());
    if (jbAdd(gJson, sizeof(gJson), &u, extra)) copyClip(gApnFlagCand, sizeof(gApnFlagCand), apnSrcFlag());
  }
  if (!jbAdd(gJson, sizeof(gJson), &u, "}")) return false;
  return jsonShapeOk(gJson);
}

static bool buildCmdJson(const char* id, const char* cmd, const char* output, const char* error) {
  size_t u = 0;
  gJson[0] = 0;
  if (!jbAdd(gJson, sizeof(gJson), &u, "{\"v\":2,\"t\":\"c\",\"i\":\"")) return false;
  if (!appendEsc(gJson, sizeof(gJson), &u, id)) return false;
  if (!jbAdd(gJson, sizeof(gJson), &u, "\",\"c\":\"")) return false;
  if (!appendEsc(gJson, sizeof(gJson), &u, cmd)) return false;
  if (!jbAdd(gJson, sizeof(gJson), &u, "\",\"o\":\"")) return false;
  if (!appendEsc(gJson, sizeof(gJson), &u, output ? output : "")) return false;
  if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
  if (error && error[0]) {
    if (!jbAdd(gJson, sizeof(gJson), &u, ",\"e\":\"")) return false;
    if (!appendEsc(gJson, sizeof(gJson), &u, error)) return false;
    if (!jbAdd(gJson, sizeof(gJson), &u, "\"")) return false;
  }
  return jbAdd(gJson, sizeof(gJson), &u, "}") && jsonShapeOk(gJson);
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

// POST /enroll is text/plain with X-Enroll-Key, not JSON and not X-Device-Key.
// gHttp holds the key. Do not print gHttp or gJson for this request.
static bool buildEnrollHttp(const char* verbPath) {
  const char* body = gJson;
  int blen = (int)strlen(body);
  int n = snprintf(gHttp, sizeof(gHttp),
                   "POST %s HTTP/1.1\r\n"
                   "Host: %s\r\n"
                   "Content-Type: text/plain\r\n"
                   "X-Enroll-Key: %s\r\n"
                   "Content-Length: %d\r\n"
                   "Connection: close\r\n"
                   "User-Agent: MeshCore-RAK-LTE/" FORK_VERSION "\r\n"
                   "\r\n"
                   "%s",
                   verbPath, gHost, gEnroll, blen, body);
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
  // Portal replies never carry an exact position or a full ICCID.
  remoteRedact(reply, sizeof(reply));
  Pend& p = gPend[gPendN++];
  copyClip(p.id, sizeof(p.id), id);
  copyClip(p.cmd, sizeof(p.cmd), text);
  copyClip(p.output, sizeof(p.output), reply);
  savePending();
  // Same-session ack. Phase 3 posts it; a later check-in must not send it twice.
  addAck(id, text, reply, nullptr);
}

// Portal "lte at <cmd>" / "lte at! <sec> <cmd>". remoteCmdAllowed() already checked the AT text.
static void queueUserAt(const char* id, const char* rest) {
  AtUser u;
  int sec = -1;
  AtCliKind kind = atParseCli(rest, &sec, &u);
  if (kind == AT_CLI_NONE || !u.ok) {
    addAck(id, rest, "", "Err - lte at <cmd>");
    return;
  }
  if (kind == AT_CLI_BANG && (sec < 1 || sec > REMOTE_AT_MAX_SEC)) {
    addAck(id, rest, "", "Err - lte at! 1..60 s");
    return;
  }
  if (gUserAtN >= kMaxUserAt) {
    addAck(id, rest, "", "Err - 2 AT per check-in");
    return;
  }
  UserAt& q = gUserAt[gUserAtN++];
  copyClip(q.id, sizeof(q.id), id);
  copyClip(q.cmd, sizeof(q.cmd), rest);
  memcpy(q.at, u.text, u.len);
  q.at[u.len] = 0;
  q.len = u.len;
  uint32_t ms = (kind == AT_CLI_BANG) ? (uint32_t)sec * 1000UL : gAtTimeoutMs;
  if (ms > (uint32_t)REMOTE_AT_MAX_SEC * 1000UL) ms = (uint32_t)REMOTE_AT_MAX_SEC * 1000UL;
  if (ms < 1000UL) ms = 1000UL;
  q.ms = ms;
}

static void userAtAck(const UserAt& q, const char* output, const char* error) {
  char out[200];
  copyClip(out, sizeof(out), output ? output : "");
  if (textHasExactPos(out)) copyClip(out, sizeof(out), "(position is serial only)");
  remoteRedact(out, sizeof(out));
  char clean[200];
  sanitizeInto(clean, sizeof(clean), out);
  addAck(q.id, q.cmd, clean, error);
  if (gPendN < kMaxPending) {
    Pend& p = gPend[gPendN++];
    copyClip(p.id, sizeof(p.id), q.id);
    copyClip(p.cmd, sizeof(p.cmd), q.cmd);
    copyClip(p.output, sizeof(p.output), error && error[0] ? error : clean);
    savePending();
  }
}

// Called from prepHttp at the start of the ack phase. True when an AT was sent
// (the session waits in UserAtWait), false when none is left.
static bool startUserAt() {
  while (gUserAtIdx < gUserAtN) {
    UserAt& q = gUserAt[gUserAtIdx];
    Serial.println("lte portal at: sending");
    if (issueN(q.at, q.len, q.ms)) {
      gHsub = HSub::UserAtWait;
      return true;
    }
    gUserAtIdx++;
    userAtAck(q, "", "Err - AT send failed");
  }
  return false;
}

static void finishUserAt(BG77Modem::Status st) {
  gAwait = false;
  gHsub = HSub::Prep;
  if (gUserAtIdx >= gUserAtN) return;
  UserAt& q = gUserAt[gUserAtIdx++];
  char out[200];
  respSummary(gModem.response(), out, sizeof(out), true);
  const char* err = nullptr;
  if (st == BG77Modem::Status::Timeout) err = "AT timeout";
  else if (st != BG77Modem::Status::Ok) err = "AT error";
  if (!out[0] && !err) copyClip(out, sizeof(out), "OK");
  Serial.print("lte portal at: ");
  Serial.println(err ? err : "done");
  userAtAck(q, out, err);
}

static void handleWorkerCmd(const char* id, const char* command) {
  // Exact allowlist on the raw text. Trim, case, and extra spaces are refused
  // before the case-insensitive dispatcher runs.
  if (!remoteCmdAllowed(command)) {
    addAck(id, command ? command : "", "", "Err - not allowed remotely");
    return;
  }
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
    long sec = 0;
    if (!cliParseLong(rest, kMinInterval, kMaxInterval, &sec)) {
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
    else if (strncmp(rest, "lte at ", 7) == 0 || strncmp(rest, "lte at! ", 8) == 0) queueUserAt(id, rest);
    else queueCli(id, rest);
  } else {
    addAck(id, cmd, "", "ignored");
  }
}

static void parseCommandBody(const char* buf) {
  gAckN = 0;
  gUserAtN = 0;
  gUserAtIdx = 0;
  LteCmdLine lines[kMaxAcks];
  int n = lteParseCommandLines(buf, lines, kMaxAcks);
  for (int i = 0; i < n; i++) handleWorkerCmd(lines[i].id, lines[i].text);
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
    if (sscanf(p, "+CSQ: %d,%d", &a, &b) == 2) {
      if (lteCsqApplyRaw(&gCsq, a)) gSawCsq = true;
    }
  }
  p = strstr(buf, "+QCSQ:");
  if (p) {
    const char* c = strchr(p, ',');
    int rssi = 0, rsrp = 0, sinr = 0, rsrq = 0;
    if (c && sscanf(c, ",%d,%d,%d,%d", &rssi, &rsrp, &sinr, &rsrq) == 4) {
      gRsrp = rsrp;
      gRsrq = rsrq;
      gHaveRf = true;
      if (lteCsqApplyRssi(&gCsq, rssi)) gSawCsq = true;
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
        gSawOp = gOp[0] != 0;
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

// Auto-update runs only after a successful check-in. Kinds 3 and 4 were
// text-message check/start and are not started here. Kind 5 stays auto.
static bool maybeOtaAfter(bool checkinOk) {
  if (gReboot || gPowerOff) return false;
#if defined(LTE_OTA) && LTE_OTA
  if (checkinOk) {
    // When UDP v2 is active and healthy, update availability rides in the 29-byte UDP reply
    // (X-Ota-Latest-Seq -> RespFlagOta), eliminating daily HTTPS GitHub manifest checks.
    if (gUdpOn && !gUdpFallbackHttp) {
      if (gUdpLatestOtaSeq > (uint32_t)FW_OTA_SEQ && lteOtaAutoDue(millis())) {
        gUdpLatestOtaSeq = 0;
        lteOtaAutoStamp(millis());
        if (lteOtaBegin(5)) return true;
      }
      return false;
    }
    if (lteOtaAutoDue(millis())) {
      lteOtaAutoStamp(millis());
      if (lteOtaBegin(5)) return true;
    }
  }
#else
  (void)checkinOk;
#endif
  return false;
}

static void httpFinished() {
  if (gDnsCount) {
    Serial.print("lte dns: retries ");
    Serial.println((int)gDnsCount);
  }
  finishCheckin(gHttpOk);
}

static void finishCheckin(bool ok) {
  gBootWake = false;
  if (ok) {
    resultSet("ok");
  } else {
    if (!gSessResult) resultSet("checkin: no status post");
    Serial.print("lte fail: ");
    Serial.println(gLastResult);
  }
  if (ok) maybeWipeEnroll();
  noteAttemptDone(ok);
  if (gGpsWaitBoot && lteBootGpsAfterCheckin(ok, gFailCount)) {
    gGpsWaitBoot = false;
    gGpsNextMs = millis();
  }
  Serial.println(ok ? "lte: check-in done" : "lte: check-in finished with error");
  if (maybeOtaAfter(ok)) return;
  gGoal = Goal::None;
  endSessionStay();
}

static void failEnroll(const char* why, bool answered) {
  gDoEnroll = false;
  failSession(why);
  if (!answered) return;
  // A 404 or a 200 with a bad body is rate-limited. Wait at least an hour.
  // The interval part is capped at 1 h so a 24 h heartbeat does not stretch it.
  uint32_t wait = lteEnrollFailWaitMs(gInterval);
  gFailCount = 0;
  gBackoffMs = wait;
  gNextDue = millis() + wait;
}

static void failHttp(const char* why) {
  failSession(why);
}

static void loadUdpCtr() {
  if (gUdpCtrLoaded || !gFs) return;
  gUdpCtrLoaded = true;
  if (!gFs->exists(kUdpCtrPath)) return;
  File f = gFs->open(kUdpCtrPath, FILE_O_READ);
  if (!f) return;
  char b[32];
  size_t n = 0;
  while (f.available() && n + 1 < sizeof(b)) b[n++] = (char)f.read();
  f.close();
  b[n] = 0;
  unsigned long ep = 0, ct = 0;
  if (sscanf(b, "%lu %lu", &ep, &ct) == 2 && ep <= 65535UL && ct <= 0xFFFFFFUL) {
    gUdpEpoch = (uint16_t)ep;
    gUdpCtr = (uint32_t)ct;
  }
}

static uint32_t nextUdpCtr(uint16_t epoch) {
  loadUdpCtr();
  if (epoch > gUdpEpoch) {
    gUdpEpoch = epoch;
    gUdpCtr = 1;
  } else {
    gUdpCtr++;
    if (gUdpCtr == 0 || gUdpCtr > 0xFFFFFEUL) gUdpCtr = 1;
  }
  if (gFs) {
    char b[32];
    snprintf(b, sizeof(b), "%u %lu\n", (unsigned)gUdpEpoch, (unsigned long)gUdpCtr);
    gFs->remove(kUdpCtrPath);
    writeWhole(kUdpCtrPath, b);
  }
  return gUdpCtr;
}

static int buildUdpCheckin(uint8_t* out, size_t cap) {
  gV2Cand = gV2Sent;
  const uint32_t upS = (uint32_t)(millis() / 1000UL);
  const bool full = !gV2Sent.bootSent || gV2Sent.deltaCount >= kUdpFullResyncEvery || upS < gV2Sent.uptimeS || (upS - gV2Sent.uptimeS) > 65535UL;
  const bool isDelta = !full;
  gV2Cand.uptimeS = upS;
  gV2Cand.deltaCount = full ? 0 : (uint8_t)(gV2Sent.deltaCount + 1);

  UdpCheckinEnc e;
  udpCiBeginV2(&e, out, cap, isDelta ? (upS - gV2Sent.uptimeS) : upS, (uint8_t)gWakeCode, false, isDelta);

  // Bit 0..6: battery, signal, registration (changed-only beyond threshold on delta)
  if (gIdleMv > 0) {
    uint16_t bvCv = (uint16_t)((gIdleMv + 5) / 10);
    uint8_t bp = (uint8_t)battPct(gIdleMv);
    if (full || abs((int)bvCv - (int)gV2Sent.bvCv) >= 2) {
      if (udpCiPutU16(&e, 0, bvCv)) gV2Cand.bvCv = bvCv;
    }
    if (full || abs((int)bp - (int)gV2Sent.bp) >= 1) {
      if (udpCiPutU8(&e, 1, bp)) gV2Cand.bp = bp;
    }
  }
  if (gLoadMv > 0) {
    uint16_t blCv = (uint16_t)((gLoadMv + 5) / 10);
    if (full || abs((int)blCv - (int)gV2Sent.blCv) >= 2) {
      if (udpCiPutU16(&e, 2, blCv)) gV2Cand.blCv = blCv;
    }
  }
  if (full || abs((int)gCsq - (int)gV2Sent.csq) >= 2) {
    if (udpCiPutU8(&e, 3, (uint8_t)gCsq)) gV2Cand.csq = (uint8_t)gCsq;
  }
  if (gHaveRf) {
    if (full || !gV2Sent.haveRf || abs((int)gRsrp - (int)gV2Sent.rsrp) >= 2) {
      if (udpCiPutRsrpV2(&e, (int16_t)gRsrp)) gV2Cand.rsrp = (int16_t)gRsrp;
    }
    if (full || !gV2Sent.haveRf || abs((int)gRsrq - (int)gV2Sent.rsrq) >= 2) {
      if (udpCiPutI8(&e, 5, (int8_t)gRsrq)) gV2Cand.rsrq = (int8_t)gRsrq;
    }
    gV2Cand.haveRf = true;
  }
  if (gReg >= 0 && (full || (int8_t)gReg != gV2Sent.reg)) {
    if (udpCiPutU8(&e, 6, (uint8_t)gReg)) gV2Cand.reg = (int8_t)gReg;
  }

  // Bit 7..11: version, build, seq, 1-byte carrier ID, modem_fw (boot or change only)
  if (!gV2Sent.bootSent) {
    udpCiPutStr(&e, 7, FORK_VERSION, 32);
    udpCiPutStr(&e, 8, FORK_BUILD_ID, 16);
    udpCiPutU32(&e, 9, (uint32_t)FW_OTA_SEQ);
  }
  if (gOp[0] && (!gV2Sent.bootSent || strcmp(gOp, gV2Sent.op) != 0)) {
    if (udpCiPutCarrierV2(&e, gOp)) copyClip(gV2Cand.op, sizeof(gV2Cand.op), gOp);
  }
  if (gModemFw[0] && (!gV2Sent.bootSent || strcmp(gModemFw, gV2Sent.modemFw) != 0)) {
    if (udpCiPutStr(&e, 11, gModemFw, 40)) copyClip(gV2Cand.modemFw, sizeof(gV2Cand.modemFw), gModemFw);
  }

  // Bit 12..21: modem/SIM diagnostics (boot or change only; omit ag/sf when steady ok)
  {
    const char* mw = modemReportWord(currentModemReport());
    if (!gV2Sent.bootSent || strcmp(mw, gV2Sent.modemWord) != 0) {
      if (udpCiPutStr(&e, 12, mw, 16)) copyClip(gV2Cand.modemWord, sizeof(gV2Cand.modemWord), mw);
    }
    snapFromSession();
    const char* simSt = gSnap.state[0] ? gSnap.state : "unknown";
    if (!gV2Sent.bootSent || strcmp(simSt, gV2Sent.simState) != 0) {
      if (udpCiPutStr(&e, 13, simSt, 16)) copyClip(gV2Cand.simState, sizeof(gV2Cand.simState), simSt);
    }
    const char* resW = lteMsgResultWord(gSessResult, gLastResult);
    if (!resW || !resW[0]) resW = "boot";
    if (!gV2Sent.bootSent || strcmp(resW, "ok") != 0) udpCiPutStr(&e, 14, resW, 22);
    if (gSnap.cme >= 0) udpCiPutI16(&e, 15, (int16_t)gSnap.cme);
    if (gSnap.statEn >= 0) {
      char qs[16];
      snprintf(qs, sizeof(qs), "%d,%d", gSnap.statEn, gSnap.statIns);
      if (!gV2Sent.bootSent || strcmp(qs, gV2Sent.qs) != 0) {
        if (udpCiPutStr(&e, 16, qs, 12)) copyClip(gV2Cand.qs, sizeof(gV2Cand.qs), qs);
      }
    }
    if (gSnap.detEn >= 0) {
      char qd[16];
      snprintf(qd, sizeof(qd), "%d,%d", gSnap.detEn, gSnap.detLvl);
      if (!gV2Sent.bootSent || strcmp(qd, gV2Sent.qd) != 0) {
        if (udpCiPutStr(&e, 17, qd, 12)) copyClip(gV2Cand.qd, sizeof(gV2Cand.qd), qd);
      }
    }
    const bool simDiag = simDiagDue();
    if (simDiag && gSnap.qini >= 0 && (!gV2Sent.bootSent || gSnap.qini != gV2Sent.qi)) {
      if (udpCiPutI16(&e, 18, (int16_t)gSnap.qini)) gV2Cand.qi = gSnap.qini;
    }
    uint32_t nowMs = millis();
    if (simDiag && gTrack.lastReadyMs && nowMs >= gTrack.lastReadyMs) {
      udpCiPutU32(&e, 19, (uint32_t)((nowMs - gTrack.lastReadyMs) / 1000UL));
    }
    if (simDiag) udpCiPutU16(&e, 20, (uint16_t)gTrack.failCount);
    if (simDiag && gTrack.flap && gTrack.cme >= 0) udpCiPutI16(&e, 21, (int16_t)gTrack.cme);
  }

  // Bit 22..29: location (full resync or when changed)
  bool sendLqServer = false;
  {
    double lat = 0, lon = 0;
    const char* lsrc = nullptr;
    bool fresh = false;
    if (gExactValid && gpsCoordValid(gExactLat, gExactLon)) {
      lat = gExactLat;
      lon = gExactLon;
      lsrc = "gps";
      fresh = gExactFresh;
    } else if (gGetStored && gGetStored(&lat, &lon) && gpsCoordValid(lat, lon)) {
      lsrc = "manual";
    }
    if (gLocPol != LteLocPolicy::Hidden) {
      const char* srcW = lsrc ? lsrc : "none";
      if (lsrc && gLocPol == LteLocPolicy::Coarse) {
        lat = round(lat * 100.0) / 100.0;
        lon = round(lon * 100.0) / 100.0;
      }
      bool locChanged = full || !gV2Sent.haveLoc || strcmp(srcW, gV2Sent.locSrc) != 0 ||
                        (lsrc && (fabs(lat - gV2Sent.lat) >= 0.0001 || fabs(lon - gV2Sent.lon) >= 0.0001));
      if (locChanged) {
        if (udpCiPutStr(&e, 22, srcW, 8)) copyClip(gV2Cand.locSrc, sizeof(gV2Cand.locSrc), srcW);
        if (lsrc) {
          udpCiPutCoord(&e, 23, lat);
          udpCiPutCoord(&e, 24, lon);
          gV2Cand.lat = lat;
          gV2Cand.lon = lon;
          gV2Cand.haveLoc = true;
          if (gLocPol == LteLocPolicy::Precise && fresh) {
            int hd = (int)lround((double)gExactHdop * 10.0);
            if (hd < 0) hd = 0;
            if (hd > 255) hd = 255;
            udpCiPutU8(&e, 25, (uint8_t)hd);
            udpCiPutU8(&e, 26, (uint8_t)(gExactSats > 255 ? 255 : (gExactSats < 0 ? 0 : gExactSats)));
            udpCiPutU32(&e, 27, (uint32_t)((millis() - gExactMs) / 1000UL));
          }
        }
      }
    }
    const char* meshW = gGpsMesh == GpsMesh::Coarse ? "coarse" : "off";
    if (full || strcmp(meshW, gV2Sent.locMesh) != 0) {
      if (udpCiPutStr(&e, 28, meshW, 8)) copyClip(gV2Cand.locMesh, sizeof(gV2Cand.locMesh), meshW);
    }
    const char* res = locResWord(gLocRes);
    if (res && (full || strcmp(res, gV2Sent.locRes) != 0)) {
      if (udpCiPutStr(&e, 29, res, 12)) copyClip(gV2Cand.locRes, sizeof(gV2Cand.locRes), res);
    }
    if (gLocReqJson == LocReq::Server) {
      sendLqServer = true;
      gLocReqJson = LocReq::None;
    }
  }

  // Bit 30..31: push status, interval (boot or change only)
  {
    char pfield[24];
    if (pushStatusField(pfield, sizeof(pfield), gPushUp ? 1 : 0, gPushPort) > 0 &&
        (!gV2Sent.bootSent || strcmp(pfield, gV2Sent.push) != 0)) {
      if (udpCiPutStr(&e, 30, pfield, 32)) copyClip(gV2Cand.push, sizeof(gV2Cand.push), pfield);
    }
    gPushReported = gPushUp;
    if (!gV2Sent.bootSent || gInterval != gV2Sent.interval) {
      if (udpCiPutU32(&e, 31, (uint32_t)gInterval)) gV2Cand.interval = gInterval;
    }
  }

  // Optional tagged fields
  if (gIp[0] && (!gV2Sent.bootSent || strcmp(gIp, gV2Sent.ip) != 0)) {
    if (udpCiAddTagStr(&e, UDP_TAG_IP, gIp, 48)) copyClip(gV2Cand.ip, sizeof(gV2Cand.ip), gIp);
  }
  if (gIccid[0] && (!gV2Sent.bootSent || strcmp(gIccid, gV2Sent.iccid) != 0)) {
    if (udpCiAddTagStr(&e, UDP_TAG_IC, gIccid, 24)) copyClip(gV2Cand.iccid, sizeof(gV2Cand.iccid), gIccid);
  }
#if defined(LTE_OTA) && LTE_OTA
  {
    char ot[72];
    if (lteOtaReportText(ot, sizeof(ot)) > 0 && (full || strcmp(ot, gV2Sent.ota) != 0)) {
      if (udpCiAddTagStr(&e, UDP_TAG_OT, ot, 72)) copyClip(gV2Cand.ota, sizeof(gV2Cand.ota), ot);
    }
  }
#endif
  if (gDnsCount) udpCiAddTagU16(&e, UDP_TAG_DN, (uint16_t)gDnsCount);
  if (sendLqServer) udpCiAddTagStr(&e, UDP_TAG_LQ, "server", 8);
  if (gExec) {
    char scmd[16];
    memcpy(scmd, "sensors read", 13);
    char sbuf[180];
    sbuf[0] = 0;
    gExec(scmd, sbuf);
    udpCiAddSensorsBin(&e, sbuf, gV2Sent.sensors, gV2Sent.sensorN, gV2Cand.sensors, &gV2Cand.sensorN, full);
  }
  return udpCiFinish(&e);
}

static bool startUdpJob(uint8_t op, const uint8_t* pt, size_t ptLen) {
  uint8_t key[16];
  udpDeriveKey(gSessToken, strlen(gSessToken), key);
  uint32_t nowSec = gClockGet ? gClockGet() : 0;
  uint16_t epoch = (nowSec >= 1700000000UL) ? udpEpoch(nowSec) : (gUdpEpoch ? gUdpEpoch : 1);
  uint32_t ctr = nextUdpCtr(epoch);
  int n = udpSealVer(key, UDP_VERSION_2, UDP_DIR_REQ, op, gSessId, epoch, ctr, pt, ptLen, gUdpDgram, sizeof(gUdpDgram));
  if (n <= 0) return false;
  gUdpDgramLen = (uint16_t)n;
  gUdpSentEpoch = epoch;
  gUdpSentCtr = ctr;
  gUdpSentOp = op;

  crumbAt("udp job");
  Serial.print("lte udp: send op=");
  Serial.print((int)op);
  Serial.print(" len=");
  Serial.print(n);
  Serial.print(" ctr=");
  Serial.println((unsigned long)ctr);

  gHsub = HSub::TlsWait;
  gAwait = false;
  TlsSockJob& j = gTlsJob;
  memset(&j, 0, sizeof(j));
  copyClip(j.host, sizeof(j.host), LTE_UDP_HOST);
  j.req = (const char*)gUdpDgram;
  j.reqLen = gUdpDgramLen;
  j.epoch = nowSec;
  j.resp = (char*)gCap;
  j.respCap = (uint16_t)sizeof(gCap);
  j.limitMs = 25000UL;
  j.udpMode = true;
  j.udpPort = gUdpTriedAltPort ? (uint16_t)LTE_UDP_ALT_PORT : (uint16_t)LTE_UDP_PORT;
  j.udpRxTimeoutMs = 6000UL;
  j.pdpSeqValid = true;
  j.pdpSeq0 = gPdpSeq0;
  j.allowRebuild = false;
  gTlsPending = true;
  if (!tlsSockStart(&gModem, &j)) {
    gTlsPending = false;
    return false;
  }
  return true;
}

static bool tryStartUdpPhase() {
  if (!gUdpOn || gUdpFallbackHttp) return false;
  if (gHttpPhase != 0 && gHttpPhase != 1 && gHttpPhase != 3) return false;
  uint8_t devBin[7];
  if (!gSessId[0] || !gSessToken[0] || !udpPackId(gSessId, devBin)) return false;

  uint32_t nowSec = gClockGet ? gClockGet() : 0;
  if (nowSec < 1700000000UL) {
    // Clock not synced yet: send PING to get server_unix from PONG.
    return startUdpJob(UDP_OP_PING, nullptr, 0);
  }
  uint8_t pt[UDP_MAX_DGRAM - UDP_OVERHEAD];
  if (gHttpPhase == 0) {
    Pend& p = gPend[gHttpIndex];
    int n = udpBuildCmdAck(p.id, p.cmd, p.output, nullptr, pt, sizeof(pt), false);
    if (n < 0) return false;
    return startUdpJob(UDP_OP_CMDACK, pt, (size_t)n);
  }
  if (gHttpPhase == 1) {
    gLoadMv = gLastMv;
    if (gBoard) {
      uint16_t mv = gBoard->getBattMilliVolts();
      if (mv) gLoadMv = mv;
    }
    int n = buildUdpCheckin(pt, sizeof(pt));
    if (n < 0) return false;
    return startUdpJob(UDP_OP_CHECKIN, pt, (size_t)n);
  }
  if (gHttpPhase == 3) {
    if (gHttpIndex == 0 && startUserAt()) return true;
    if (gHttpIndex >= gAckN) {
      gHttpPhase = 4;
      return true;
    }
    Ack& a = gAcks[gHttpIndex];
    int n = udpBuildCmdAck(a.id, a.cmd, a.output, a.error[0] ? a.error : nullptr, pt, sizeof(pt), false);
    if (n < 0) return false;
    return startUdpJob(UDP_OP_CMDACK, pt, (size_t)n);
  }
  return false;
}

static bool prepHttp() {
  gHttpWhy[0] = 0;
  char path[80];
  bool isGet = false;
  if (gHttpPhase == 0 && gHttpIndex >= gPendN) {
    gHttpPhase = 1;
    gHttpIndex = 0;
  }
  if (tryStartUdpPhase()) return true;
  if (gHttpPhase == 0) {
    Pend& p = gPend[gHttpIndex];
    if (!buildCmdJson(p.id, p.cmd, p.output, nullptr)) return false;
    snprintf(path, sizeof(path), "/ingest/%s", gSessId);
  } else if (gHttpPhase == 5) {
    char hw[17];
    fillHw(hw);
    Serial.print("lte enroll: hw=");
    Serial.println(hw);
    if (lteBuildEnrollBody(gJson, sizeof(gJson), hw, gIccid[0] ? gIccid : nullptr, FORK_VERSION, FORK_BUILD_ID) < 0)
      return false;
    snprintf(path, sizeof(path), "/enroll");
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
    snprintf(path, sizeof(path), "/api/dev/%s/commands?src=checkin", gSessId);
  } else if (gHttpPhase == 3) {
    if (gHttpIndex == 0 && startUserAt()) return true;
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
      failHttp("Err - redirect url too long");
      return false;
    }
  } else {
    // Path can be ~1.4 KB. gCap is free until the next TLS job.
    if (!httpSplitHttps(gActiveUrl, gHost, sizeof(gHost), (char*)gCap, sizeof(gCap))) {
      failHttp("url");
      return false;
    }
    verbPath = (const char*)gCap;
  }
  bool built = (gHttpPhase == 5) ? buildEnrollHttp(verbPath) : buildHttp(verbPath, isGet);
  if (!built) {
    failHttp("Err - redirect url too long");
    return false;
  }
  return startTlsJob();
}

static void advanceHttpJob(bool ok) {
  char why[48];
  if (gHttpPhase == 5) {
    if (!ok) {
      lteHttpFailText(why, sizeof(why), "enroll http", gHttpWhy);
      failEnroll(why, false);
    }
    return;
  }
  if (gHttpPhase == 0) {
    if (ok) dropPending(gHttpIndex);
    else gHttpIndex++;
  } else if (gHttpPhase == 1) {
    gHttpOk = ok;
    if (ok) {
      gV2Sent = gV2Cand;
      gV2Sent.bootSent = true;
      simDiagCommit();
      if (gApnFlagCand[0]) copyClip(gApnFlagSent, sizeof(gApnFlagSent), gApnFlagCand);
      if (gSkipPhase2) {
        gHttpIndex = 0;
        gHttpPhase = (gAckN > 0 || gUserAtN > 0) ? 3 : 4;
      } else {
        gHttpPhase = 2;
      }
    } else {
      gSkipPhase2 = false;
      lteHttpFailText(why, sizeof(why), "status post failed", gHttpWhy);
      resultSet(why);
      gHttpPhase = 2;
    }
  } else if (gHttpPhase == 2) {
    gHttpPhase = 3;
    gHttpIndex = 0;
    if (!ok) gAckN = 0;
  } else if (gHttpPhase == 3) {
    if (ok && gHttpIndex < gAckN) {
      for (int i = 0; i < gPendN; i++) {
        if (strcmp(gPend[i].id, gAcks[gHttpIndex].id) == 0) {
          dropPending(i);
          break;
        }
      }
    }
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

static bool startPdpRebuild(const char* why) {
  if (!lteRebuildAllowed(gPdpRebuilds, (uint32_t)(millis() - gSessionT0), kSessionMs)) return false;
  gPdpRebuilds++;
  gDnsCount++;
  gPdpActTry = 0;
  gPdpRegWaits = 0;
  Serial.print("lte pdp: rebuild ");
  Serial.print((int)gPdpRebuilds);
  Serial.print(" (");
  Serial.print(why);
  Serial.println(")");
  gPushUp = 0;
  gPushCloseFirst = 0;
  gDnsSettled = false;
  gHsub = HSub::PdpReg;
  gAwait = false;
  return true;
}

// 200 reply to POST /enroll. The buffer holds the token. Do not print it.
static void enrollFromReply(const char* buf) {
  char id[40];
  char tok[88];
  if (!lteParseEnrollReply(buf, id, sizeof(id), tok, sizeof(tok))) {
    failEnroll("enroll bad reply", true);
    return;
  }
  Serial.print("lte enroll: ok id=");
  Serial.print(id);
  logLast4(" token ..", tok);
  if (!commitEnroll(id, tok)) {
    failEnroll("enroll save", false);
    return;
  }
  copySess();
  gDoEnroll = false;
  gHttpPhase = lteHttpPhaseAfterEnrollOk();
  gHttpIndex = 0;
  gHsub = HSub::Prep;
  gAwait = false;
  gUseAbs = false;
  gHops = 0;
}

// A context rebuild in this session (TLS retry, or registration lost) closed
// the UDP listener. Open it again before the next request so the status and
// command replies report what the repeater idles with. Capped per session.
static bool pushReopenInHttp() {
  if ((uint32_t)(millis() - gSessionT0) > kSessionMs - 60000UL) return false;
  int registered = (gReg < 0 || gReg == 1 || gReg == 5) ? 1 : 0;
  int plan = pushSessionPlan(gPushOn, gPushUp, gPushCloseFirst, registered, gPushSessTries);
  if (plan == PUSH_PLAN_NONE) return false;
  Serial.println("lte push: reopening listener after context rebuild");
  gHsub = (plan == PUSH_PLAN_CLOSE_OPEN) ? HSub::PushClose : HSub::PushOpen;
  gAwait = false;
  return true;
}

static void httpOnResult(BG77Modem::Status st) {
  if (gHsub == HSub::UserAtWait) {
    finishUserAt(st);
    return;
  }
  if (gHsub == HSub::PushCloseWait) {
    // ERROR just means nothing was open on the id.
    gPushUp = 0;
    gPushCloseFirst = 0;
    gHsub = HSub::PushOpen;
    gAwait = false;
    return;
  }
  if (gHsub == HSub::PushOpenWait) {
    gPushSessTries++;
    PushUrcScan sc;
    pushUrcInit(&sc);
    pushScanUrc(gModem.response(), PUSH_CONN_ID, &sc);
    PushDecide d;
    pushDecide(&sc, &d);
    if (d.up) {
      gPushUp = 1;
      gPushCloseFirst = 0;
      gPushRetry = 0;
      Serial.print("lte push: listening udp ");
      Serial.println((unsigned)gPushPort);
    } else {
      gPushUp = 0;
      gPushCloseFirst = 1;
      gPushRetry = millis() + 30000UL;
      Serial.println("lte push: listener did not open");
    }
    gAwait = false;
    gPrepHold = true;
    gHsub = HSub::Prep;
    return;
  }
  // CME 13/14 after the session has started ends it. Credentials stay.
  {
    SimCpinParse p = simParseCpin(gModem.response());
    if (p.cme == 13 || p.cme == 14) {
      simTrackNoteCme(&gTrack, p.cme, millis());
      failSession("sim failure");
      return;
    }
  }
  if (gHsub == HSub::PdpRegWait) {
    // +CEREG: <n>,<stat>[,...]
    const char* c = strstr(gModem.response(), "+CEREG:");
    int stat = -1;
    if (c) {
      const char* q = strchr(c, ',');
      if (q && q[1] >= '0' && q[1] <= '9') stat = q[1] - '0';
    }
    Serial.print("lte pdp: cereg ");
    Serial.println(stat);
    gAwait = false;
    bool regd = (stat == 1 || stat == 5);
    if (gPdpPrecheck && regd && gPdpRegWaits == 0) {
      gPdpPrecheck = false;  // healthy: no rebuild
      gPrepHold = true;
      gHsub = HSub::Prep;
      return;
    }
    if (!regd && gPdpRegWaits < 25) {
      // Not registered (searching): a POST now would just sit in its 90 s timeout. Poll up to
      // 75 s for the network to come back before rebuilding the context.
      gPdpRegWaits++;
      gWaitUntil = millis() + 3000UL;
      gHsub = HSub::PdpReg;
      return;
    }
    if (gPdpPrecheck) {
      gPdpPrecheck = false;
      gPdpRebuilds++;
      gDnsCount++;
      gPdpActTry = 0;
      Serial.println("lte pdp: registration was lost, rebuilding context");
    }
    gHsub = HSub::PdpAtt;
    return;
  }
  if (gHsub == HSub::PdpAttWait) {
    const char* c = strstr(gModem.response(), "+CGATT:");
    int att = (c && c[8] >= '0' && c[8] <= '9') ? c[8] - '0' : -1;
    Serial.print("lte pdp: cgatt ");
    Serial.println(att);
    gHsub = (att == 0) ? HSub::PdpAttSet : HSub::PdpProbe;
    gAwait = false;
    return;
  }
  if (gHsub == HSub::PdpAttSetWait) {
    gPdpRegWaits = 0;  // wait for registration again after the attach
    gHsub = HSub::PdpReg;
    gAwait = false;
    return;
  }
  if (gHsub == HSub::PdpProbeWait) {
    bool probed = (st == BG77Modem::Status::Ok);
    bool active = probed && lteCtxActiveText(gModem.response());
    gAwait = false;
    if (lteRebuildPlan(probed, active) == LTE_PDP_ACT_ONLY) {
      Serial.println("lte pdp: no active context, activate (no deact)");
      gPushUp = 0;
      gPushCloseFirst = 0;
      gHsub = HSub::PdpAct;
    } else {
      gHsub = HSub::PdpDeact;
    }
    return;
  }
  if (gHsub == HSub::PdpDeactWait) {
    gHsub = HSub::PdpAct;
    gAwait = false;
    return;
  }
  if (gHsub == HSub::PdpActWait) {
    gHsub = HSub::PdpQ;
    gAwait = false;
    return;
  }
  if (gHsub == HSub::PdpQWait) {
    bool ip = strstr(gModem.response(), "+QIACT: 1,1,1,\"") != nullptr;
    Serial.println(ip ? "lte pdp: context active, ip ok" : "lte pdp: context has no ip");
    gPdpSeq0 = gModem.pdpDeactSeq();  // the rebuilt context is up now
    gCtxUpSeq = gPdpSeq0;
    gCtxGoodValid = false;
    copyClip(gCtxApn, sizeof(gCtxApn), gSessApn);
    gAwait = false;
    if (!ip && gPdpActTry < 2) {
      gPdpActTry++;
      Serial.println("lte pdp: no ip, activate again");
      gHsub = HSub::PdpAct;
      return;
    }
    if (!ip) Serial.println("lte pdp: still no ip");
    gPrepHold = true;
    gHsub = HSub::Prep;
    return;
  }
}

static void tlsNote(const char* tag) {
  TlsSockJob& j = gTlsJob;
  char ip1[8];
  ip1[0] = 0;
  if (j.ip[0]) {
    const char* d = strchr(j.ip, '.');
    size_t n = d ? (size_t)(d - j.ip) : 0;
    if (n > 3) n = 3;
    memcpy(ip1, j.ip, n);
    ip1[n] = 0;
  }
  char line[176];
  snprintf(line, sizeof(line), "%s: http %d len %u%s dns %s ip %s.x.x.x | dns %lu ms tcp %lu ms tls %lu ms total %lu ms%s%s",
           tag, j.status, (unsigned)j.respLen, j.truncated ? " (trunc)" : "", j.dns[0] ? j.dns : "-",
           ip1[0] ? ip1 : "-", (unsigned long)j.dnsMs, (unsigned long)j.tcpMs, (unsigned long)j.tlsMs,
           (unsigned long)j.totalMs, j.why[0] ? " | " : "", j.why);
  Serial.println(line);
}

static bool startTlsJob() {
  tsReqTo10(gHttp, gHttpLen);
  crumbAt("tls job");
  Serial.print("lte tls: start ");
  Serial.println(gHost);
  gHsub = HSub::TlsWait;
  gAwait = false;
  TlsSockJob& j = gTlsJob;
  memset(&j, 0, sizeof(j));
  copyClip(j.host, sizeof(j.host), gHost);
  j.req = gHttp;
  j.reqLen = gHttpLen;
  j.epoch = gClockGet ? gClockGet() : 0;
  j.resp = (char*)gCap;
  j.respCap = (uint16_t)sizeof(gCap);
  j.limitMs = 90000UL;
  j.pdpSeqValid = true;
  j.pdpSeq0 = gPdpSeq0;
  j.allowRebuild = false;  // check-in rebuilds the data context itself (tlsDeliver)
  gTlsPending = true;
  if (!tlsSockStart(&gModem, &j)) {
    gTlsPending = false;
    failHttp("tls start");
  }
  return true;
}

static void tlsBackToPrep() {
  if (gPhase == Phase::Http) {
    gHsub = HSub::Prep;
    gAwait = false;
  }
}

static void udpFallback(const char* why) {
  if (!gUdpTriedAltPort && LTE_UDP_ALT_PORT != LTE_UDP_PORT) {
    Serial.print("lte udp: retry alt port ");
    Serial.print((unsigned)LTE_UDP_ALT_PORT);
    Serial.print(" (");
    Serial.print(why);
    Serial.println(")");
    gUdpTriedAltPort = true;
    tlsBackToPrep();
    return;
  }
  gUdpTriedAltPort = false;
  if (gUdpConsecFails < 255) gUdpConsecFails++;
  if (gUdpConsecFails >= kUdpHttpFallbackAfter) {
    Serial.print("lte udp: fallback to https after ");
    Serial.print((unsigned)gUdpConsecFails);
    Serial.print(" fails (");
    Serial.print(why);
    Serial.println(")");
    gUdpFallbackHttp = true;
    tlsBackToPrep();
    return;
  }
  Serial.print("lte udp: fail ");
  Serial.print((unsigned)gUdpConsecFails);
  Serial.print("/");
  Serial.print((unsigned)kUdpHttpFallbackAfter);
  Serial.print(" (");
  Serial.print(why);
  Serial.println("), keeping UDP-only");
  snprintf(gHttpWhy, sizeof(gHttpWhy), "udp %s", why);
  advanceHttpJob(false);
  tlsBackToPrep();
}

static void udpDeliver() {
  TlsSockJob& j = gTlsJob;
  if (gPhase != Phase::Http || gHsub != HSub::TlsWait) return;
  if (j.status <= 0 || j.respLen < UDP_OVERHEAD) {
    udpFallback(j.why[0] ? j.why : "no reply");
    return;
  }
  gCtxGoodValid = true;
  gCtxGoodMs = millis();

  uint8_t key[16];
  udpDeriveKey(gSessToken, strlen(gSessToken), key);
  UdpHeader hdr;
  uint8_t pt[UDP_MAX_DGRAM];
  int ptLen = udpOpen(key, UDP_DIR_RESP, gUdpSentEpoch, (const uint8_t*)j.resp, j.respLen, &hdr, pt, sizeof(pt));
  if (ptLen < 0 || hdr.ctr != gUdpSentCtr) {
    udpFallback("bad reply");
    return;
  }
  if (gUdpSentOp == UDP_OP_PING && hdr.op == UDP_OP_PONG) {
    uint8_t st = 0;
    uint32_t srvUnix = 0;
    if (udpParsePong(pt, (size_t)ptLen, &st, &srvUnix) && st == UDP_ST_OK && srvUnix >= 1700000000UL) {
      if (gClockSet) gClockSet(srvUnix);
      Serial.print("lte udp: pong clock ");
      Serial.println((unsigned long)srvUnix);
      tlsBackToPrep();
      return;
    }
    udpFallback("bad pong");
    return;
  }
  uint8_t st = UDP_ST_UPSTREAM;
  uint32_t latestOtaSeq = 0;
  UdpCmdItem cmds[kMaxAcks];
  int cmdN = 0;
  bool parsedOk = (hdr.ver == UDP_VERSION_2)
                      ? udpParseRespV2(pt, (size_t)ptLen, &st, &latestOtaSeq, cmds, kMaxAcks, &cmdN)
                      : udpParseResp(pt, (size_t)ptLen, &st, cmds, kMaxAcks, &cmdN);
  if (!parsedOk) {
    udpFallback("bad resp");
    return;
  }
  if (st == UDP_ST_GONE) {
    onPortalGone();
    return;
  }
  if (st != UDP_ST_OK) {
    udpFallback(st == UDP_ST_AUTH ? "auth" : (st == UDP_ST_BAD_BODY ? "bad body" : "upstream"));
    return;
  }
  gUdpConsecFails = 0;
  gUdpTriedAltPort = false;
  if (latestOtaSeq > 0) gUdpLatestOtaSeq = latestOtaSeq;
  Serial.print("lte udp: ok len=");
  Serial.print((unsigned)j.respLen);
  Serial.print(" cmds=");
  Serial.print(cmdN);
  Serial.print(" dns=");
  Serial.print((unsigned long)j.dnsMs);
  Serial.print("ms udp=");
  Serial.print((unsigned long)j.tcpMs);
  Serial.println("ms");
  if (gHttpPhase == 1) {
    gSkipPhase2 = true;
    gAckN = 0;
    gUserAtN = 0;
    gUserAtIdx = 0;
    for (int i = 0; i < cmdN; i++) handleWorkerCmd(cmds[i].id, cmds[i].text);
  }
  advanceHttpJob(true);
  tlsBackToPrep();
}

static void tlsDeliver() {
  TlsSockJob& j = gTlsJob;
  if (j.udpMode) {
    udpDeliver();
    return;
  }
  tlsNote("lte tls");
  if (j.status > 0) {
    gCtxGoodValid = true;  // this context carries data (lteCheckinStartReusesCtx)
    gCtxGoodMs = millis();
  }
  if (gPhase != Phase::Http || gHsub != HSub::TlsWait) return;
  if (j.status <= 0) {
    snprintf(gHttpWhy, sizeof(gHttpWhy), "%s", j.why);
    uint32_t el = (uint32_t)(millis() - gSessionT0);
    if (gTlsRetry < 3 && el < kSessionMs - 45000UL) {
      gTlsRetry++;
      // A failure rebuilds the data context (QIDEACT/QIACT, no modem restart). On the bench the
      // first lookup after a carrier change never answered on either network DNS server, and every
      // check-in worked right after a rebuild. TlsSock now returns within ~17 s on a registered
      // modem instead of ~50 s, and a second rebuild (lteRebuildAllowed) covers a reselection that
      // drops the fresh context.
      if (startPdpRebuild("tls")) {
        Serial.println("lte tls: retry after context rebuild");
        return;
      }
      Serial.print("lte tls: retry ");
      Serial.println((int)gTlsRetry);
      gWaitUntil = millis() + 3000UL;
      gHsub = HSub::DnsPause;
      gAwait = false;
      return;
    }
    if (gHttpPhase == 5) {
      char why[48];
      lteHttpFailText(why, sizeof(why), "enroll http", gHttpWhy);
      failEnroll(why, false);
      return;
    }
    advanceHttpJob(false);
    tlsBackToPrep();
    return;
  }
  gTlsRetry = 0;
  int code = j.status;
  const char* resp = (const char*)gCap;
  if (isHttpRedirect(code)) {
    HttpParsed* hp = httpParsedScratch();
    HttpDecision* dec = httpDecisionScratch();
    httpParseResponse(resp, j.respLen, hp);
    httpDecideRedirect(code, hp->location, hp->has_location, gActiveUrl, gHops, dec);
    if (dec->act != HTTP_ACT_FOLLOW) {
      failHttp(dec->err ? dec->err : "redirect");
      return;
    }
    copyClip(gActiveUrl, sizeof(gActiveUrl), dec->next);
    gHops++;
    gUseAbs = true;
    tlsBackToPrep();
    return;
  }
  if (code == 410 && gHttpPhase != 5) {
    onPortalGone();
    return;
  }
  if (code != 200) {
    snprintf(gHttpWhy, sizeof(gHttpWhy), "http%d", code);
    if (gHttpPhase == 5) {
      char why[40];
      lteHttpFailText(why, sizeof(why), "enroll denied", gHttpWhy);
      failEnroll(why, true);
      return;
    }
    Serial.print("lte http: bad status ");
    Serial.println(code);
    advanceHttpJob(false);
    tlsBackToPrep();
    return;
  }
  if (gHttpPhase == 5) {
    enrollFromReply(resp);
    return;
  }
  if (gHttpPhase == 1) {
    int b = tsHttpBodyOffset(resp, j.respLen);
    const char* body = (b >= 0) ? (resp + b) : "";
    bool oldPortal = (strcmp(body, "ok\n") == 0 || strcmp(body, "ok\r\n") == 0 || strcmp(body, "ok") == 0);
    if (oldPortal) {
      gSkipPhase2 = false;
    } else {
      gSkipPhase2 = true;
      parseCommandBody(body);
    }
  } else if (gHttpPhase == 2) {
    int b = tsHttpBodyOffset(resp, j.respLen);
    parseCommandBody(b >= 0 ? resp + b : resp);
  }
  advanceHttpJob(true);
  tlsBackToPrep();
}

static void ensureSnap() {
  if (gSnapReady) return;
  simSnapInit(&gSnap);
  gSnapReady = true;
}

static void noteIccidFrom(const char* buf) {
  char iccid[24];
  if (!lteParseIccid(buf, iccid, sizeof(iccid))) return;
  ensureSnap();
  copyClip(gIccid, sizeof(gIccid), iccid);
  simIccidLast4(buf, gSnap.iccid4);
  simTrackOnIccid(&gTrack, iccid, millis());
  gIccidNote[0] = 0;
  // USB serial gets the full digit string. The mesh reply and the portal
  // status body keep the shapes they already had (last 4, and the full
  // cached digits in the existing "iccid" JSON field).
  Serial.print("lte: iccid ..");
  Serial.println(gSnap.iccid4);
}

static void noteDetFrom(const char* buf) {
  int a = 0, b = 0;
  if (!simParseQsimdet(buf, &a, &b)) return;
  ensureSnap();
  gSnap.detEn = a;
  gSnap.detLvl = b;
}

static void noteStatFrom(const char* buf) {
  int a = 0, b = 0;
  if (!simParseQsimstat(buf, &a, &b)) return;
  ensureSnap();
  gSnap.statEn = a;
  gSnap.statIns = b;
}

static void noteQiniFrom(const char* buf) {
  int s = 0;
  if (!simParseQinistat(buf, &s)) return;
  ensureSnap();
  gSnap.qini = s;
}

static bool retrySimQuery(const char* buf) {
  SimCpinParse p = simParseCpin(buf);
  if (!simCmdRetry(p.cme, gSimCmdTries)) {
    gSimCmdTries = 0;
    return false;
  }
  gSimCmdTries++;
  simTrackNoteCme(&gTrack, p.cme, millis());
  gWaitUntil = millis() + SIM_CPIN_GAP_MS;
  return true;
}

static void noteIccidFail(const char* buf) {
  SimCpinParse p = simParseCpin(buf);
  if (p.cme < 0) return;
  char note[32];
  if (simIccidFailNote(p.cme, note, sizeof(note)) <= 0) return;
  copyClip(gIccidNote, sizeof(gIccidNote), note);
  lastBodyAdd(note);
  if (simCmeRetryable(p.cme)) simTrackNoteCme(&gTrack, p.cme, millis());
}

// Step 3 sub-states after AT+CFUN=1. 0 QSIMDET?, 1 CPIN poll, 2 QSIMSTAT?,
// 3 QINISTAT (failure only, or bit 0 promotes CPIN), 4 QCCID, 5 QSIMDET=0,0,
// 6 CFUN=1,1 reboot.
static bool issueSimCmd() {
  const char* cmd = nullptr;
  uint32_t t = 5000;
  switch (gSimSub) {
    case 0: cmd = "AT+QSIMDET?"; t = 3000; break;
    case 1: cmd = "AT+CPIN?"; t = 5000; break;
    case 2: cmd = "AT+QSIMSTAT?"; t = 3000; break;
    case 3: cmd = "AT+QINISTAT"; t = 3000; break;
    case 4: cmd = "AT+QCCID"; t = 5000; break;
    case 5: cmd = "AT+QSIMDET=0,0"; t = 3000; break;
    case 6:
      gModem.expectReboot();
      gSimGateDone = false;
      cmd = "AT+CFUN=1,1";
      t = 15000;
      break;
    default: return false;
  }
  return issue(cmd, t);
}

static bool simWantClear(SimCpinKind kind) {
  return simShouldClearDet(gSimDet, kind, gSnap.detEn, gSimDetTried ? 1 : 0);
}

static void simMarkDetOff() {
  gSimDetTried = true;
  gSimDetNote = true;
  Serial.println("SIM detect disabled; modem reboot needed");
}

static void onSimSub(BG77Modem::Status st) {
  const char* buf = gModem.response();
  ensureSnap();
  // CFUN=1,1 (sub 6) often times out because the reboot drops the UART before OK.
  if (gSimSub != 6 && st == BG77Modem::Status::Timeout) {
    failSession("no AT");
    return;
  }
  if (gSimSub == 0) {
    if (st == BG77Modem::Status::Ok) gSimCmdTries = 0;
    else if (retrySimQuery(buf)) return;
    noteDetFrom(buf);
    if (gSimDet == SIMDET_OFF && simWantClear(SIM_CPIN_NONE)) {
      simMarkDetOff();
      gSimSub = 5;
      return;
    }
    gSimSub = 1;
    gCpinT0 = millis();
    gCpinArmed = true;
    return;
  }
  if (gSimSub == 1) {
    SimCpinParse p = simParseCpin(buf);
    simTrackOnCpin(&gTrack, &p, millis());
    uint32_t elapsed = gCpinArmed ? (uint32_t)(millis() - gCpinT0) : 0;
    if (p.kind != SIM_CPIN_READY && p.kind != SIM_CPIN_PIN && p.kind != SIM_CPIN_PUK &&
        simCpinAgain(p.kind, elapsed)) {
      simSnapSetCpin(&gSnap, &p);
      gWaitUntil = millis() + SIM_CPIN_GAP_MS;
      return;
    }
    SimCpinParse shown = p;
    if (p.kind != SIM_CPIN_READY && p.kind != SIM_CPIN_PIN && p.kind != SIM_CPIN_PUK &&
        p.kind != SIM_CPIN_MISSING)
      shown.kind = SIM_CPIN_RETRY;
    simSnapSetCpin(&gSnap, &shown);
    gSimFailKind = shown.kind;
    gSimSub = 2;
    return;
  }
  if (gSimSub == 2) {
    if (st == BG77Modem::Status::Ok) gSimCmdTries = 0;
    else if (retrySimQuery(buf)) return;
    noteStatFrom(buf);
    gSimSub = (gSimFailKind == SIM_CPIN_READY) ? 4 : 3;
    return;
  }
  if (gSimSub == 3) {
    if (st == BG77Modem::Status::Ok) gSimCmdTries = 0;
    else if (retrySimQuery(buf)) return;
    int qini = -1;
    if (simParseQinistat(buf, &qini)) {
      ensureSnap();
      gSnap.qini = qini;
    }
    if (gSimFailKind != SIM_CPIN_PIN && gSimFailKind != SIM_CPIN_PUK && simQiniCpinReady(qini)) {
      SimCpinParse ready;
      ready.kind = SIM_CPIN_READY;
      ready.cme = gSnap.cme;
      gSimFailKind = SIM_CPIN_READY;
      simSnapSetCpin(&gSnap, &ready);
      simTrackOnCpin(&gTrack, &ready, millis());
    }
    gSimSub = 4;
    return;
  }
  if (gSimSub == 4) {
    if (st != BG77Modem::Status::Ok) {
      if (retrySimQuery(buf)) return;
      noteIccidFail(buf);
    } else {
      gSimCmdTries = 0;
      noteIccidFrom(buf);
    }
    if (gSimFailKind == SIM_CPIN_READY) {
      gStep = 4;
      return;
    }
    if (gSimFailKind == SIM_CPIN_MISSING && simWantClear(SIM_CPIN_MISSING) && !gSimRebooted) {
      simMarkDetOff();
      gSimSub = 5;
      return;
    }
    failSession(simFailReason(gSimFailKind));
    return;
  }
  if (gSimSub == 5) {
    if (st == BG77Modem::Status::Ok) {
      gSimSub = 6;
      return;
    }
    gSimDetTried = true;
    failSession(simFailReason(gSimFailKind == SIM_CPIN_NONE ? SIM_CPIN_MISSING : gSimFailKind));
    return;
  }
  gSimRebooted = true;
  if (st == BG77Modem::Status::Ok || st == BG77Modem::Status::Timeout) {
    // Manual: AT+QSIMDET takes effect after a reboot. AT+CFUN=1,1 is that
    // reboot (<rst>=1 is valid only with <fun>=1). Once per session.
    gModem.armRebootWait();
    gPhase = Phase::Powering;
    gStep = 0;
    gSimSub = 0;
    gCpinArmed = false;
    gAwait = false;
    gSessionT0 = millis();
    return;
  }
  failSession(simFailReason(gSimFailKind == SIM_CPIN_NONE ? SIM_CPIN_MISSING : gSimFailKind));
}

static uint8_t gGnssSub = 0;
static uint8_t gEdrxSub = 0;  // check-in step 0: 0 read AT+CEDRXS?, 1 write AT+CEDRXS=0 (only when not off)
static uint8_t gQcfgSub = 0;  // steps 4/5: 0 query, 1 write (only when the saved value differs)

static void startBringupStep() {
  const uint32_t t = 8000;
  switch (gStep) {
    case 0:
      gQcfgSub = 0;
      issue("AT", 2000);
      break;
    case 1: issue("ATE0", 3000); break;
    case 2: issue("AT+CFUN=1", 15000); break;
    case 3:
      if (!issueSimCmd()) failSession("bringup at");
      break;
    // Read first; write (effect 1 = network search now) only when the saved value differs.
    case 4: issue(gQcfgSub ? "AT+QCFG=\"nwscanseq\",0203,1" : "AT+QCFG=\"nwscanseq\"", t); break;
    case 5: issue(gQcfgSub ? "AT+QCFG=\"iotopmode\",0,1" : "AT+QCFG=\"iotopmode\"", t); break;
    case 6:
      // GNSS left running (a GPS run cut short by a reset) or with priority 0 blocks
      // LTE completely (no service, csq 99). Stop it and give LTE the radio first.
      if (gGnssSub == 0) issue("AT+QGPSEND", t);
      else if (gGnssSub == 1) issue("AT+QGPSCFG=\"priority\",1", t);
      else if (gGnssSub == 2) issue("AT+CPSMS?", t);  // read first (ltePsmOffText)
      else issue("AT+CPSMS=0", t);
      break;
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
  // gDidRecover stays set for this session so a second silence fails the
  // session instead of cycling PWRKEY again. The next session clears it.
  if (gStep == 3) {
    onSimSub(st);
    return;
  }
  if (st == BG77Modem::Status::Timeout) {
    failSession("no AT");
    return;
  }
  if ((gStep == 4 || gStep == 5) && gQcfgSub == 0) {
    bool same = (st == BG77Modem::Status::Ok) &&
                lteQcfgIs(gModem.response(), gStep == 4 ? "nwscanseq" : "iotopmode", gStep == 4 ? "0203" : "0");
    if (!same) {
      gQcfgSub = 1;  // write it this once
      return;
    }
    gStep++;
    gAtTries = 0;
    return;
  }
  if (gStep == 4 || gStep == 5) gQcfgSub = 0;
  if (gStep == 7) {
    if (st == BG77Modem::Status::Ok) {
      int reg = ceregStat(gModem.response());
      if (reg >= 0) {
        gReg = reg;
        gSawReg = true;
      }
    }
#if FORK_MODEM_LIGHT_SLEEP
    if ((gReg == 1 || gReg == 5) && !gLightSent && modemLightSleepAt()) {
      gLightSent = 1;
      gModem.enableRiWake(true);
      pinMode(WB_I2C2_SCL, OUTPUT);
      digitalWrite(WB_I2C2_SCL, HIGH);
      issue(modemLightSleepAt(), 5000);
      return;
    }
#else
    (void)modemLightSleepAt();
#endif
    if (gReg == 1 || gReg == 5) {
      gModemFault = 0;
      gMaintainNext = 0;
      gDidRecover = 0;
      if (gGoal == Goal::Maintain) {
        Serial.println("lte: registered, modem stays on");
        resultSet("registered");
        endSessionStay();
        return;
      }
      gPhase = Phase::Checkin;
      gStep = 0;
      gEdrxSub = 0;
      gAtTries = 0;
      return;
    }
    // CEREG 3 is transient on a roaming SIM (a visited PLMN rejects while the
    // modem hunts, often right after GNSS). Keep polling; only the deadline fails.
    {
      int v = lteRegPollVerdict(gReg, (uint32_t)(millis() - gSessionT0), kSessionMs - 15000UL);
      if (v == LTE_REG_FAIL_DENIED) {
        failSession("registration denied");
        return;
      }
      if (v == LTE_REG_FAIL_NONE) {
        failSession("no registration");
        return;
      }
    }
    // No radio restart while searching (owner rule: the modem is never rebooted). Keep polling.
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
  if (gStep == 6 && gGnssSub < 2) {
    gGnssSub++;
    return;
  }
  if (gStep == 6 && gGnssSub == 2 && !(st == BG77Modem::Status::Ok && ltePsmOffText(gModem.response()))) {
    gGnssSub = 3;  // PSM not off: write it this once
    return;
  }
  gGnssSub = 0;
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
  gUdpFallbackHttp = false;
  gHttpPhase = lteHttpFirstPhase(gDoEnroll ? 1 : 0);
  gHttpIndex = 0;
  gHttpOk = false;
  gAckN = 0;
  gUserAtN = 0;
  gUserAtIdx = 0;
  gHsub = HSub::Prep;
  gAwait = false;
  gHops = 0;
  gUseAbs = false;
  gTlsSaw = false;
  gPdpRebuilds = 0;
  gPushSessTries = 0;
  gPdpActTry = 0;
  gDnsCount = 0;
  gRegChecked = false;
  gPdpPrecheck = false;
  gDnsSettled = false;
  gTlsRetry = 0;
}

// Step 100 is the network-time check (CTZU, QLTS, CCLK, mesh-clock or NTP rescue). Step 101 is
// AT+CMEE=1. A bad clock fails the session before the first HTTPS request. TLS itself runs on the
// nRF52 (TlsSock.cpp): no modem CA upload, QSSLCFG or QHTTPCFG.
static uint8_t gPdpSub = 0;

static void startCheckinStep() {
  if (gStep == 100) {
    if (!gTlsSaw) {
      tlsDriveInit(&gTls, gTlsVerify, false);
      tlsDriveClockOnly(&gTls);
      if (gClockGet) tlsDriveSetMeshEpoch(&gTls, gClockGet());
      gTlsSaw = true;
    }
    if (!tlsDriveNext(&gTls)) {
      if (gTls.failed) {
        failSession(gTls.err[0] ? gTls.err : "tls: clock");
        return;
      }
      gStep = 101;
      gCfgStep = 0;
      if (!issue(kHttpCfg[0], 8000)) failSession("httpcfg");
      return;
    }
    if (!gTls.cmd[0]) {
      failSession("tls: clock");
      return;
    }
    uint32_t ms = (gTls.at_ms > 0) ? (uint32_t)gTls.at_ms : 8000UL;
    bool started = gTls.urc[0] ? issueUrc(gTls.cmd, ms, gTls.urc) : issue(gTls.cmd, ms);
    if (!started) failSession("tls: clock");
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
  if (gStep == 0) {
    gPdpSub = 0;
    issue(gEdrxSub ? "AT+CEDRXS=0" : "AT+CEDRXS?", 5000);
  } else if (gStep == 1) issue("AT+CSQ", 5000);
  else if (gStep == 2) issue("AT+QCSQ", 5000);
  else if (gStep == 3) issue("AT+COPS?", 8000);
  else if (gStep == 4) issue("AT+CGMR", 5000);
  else if (gStep == 5) {
    if (gPdpSub == 0) {
      // Beta.3 rolling fix: look at the context before dropping it. A healthy context that the
      // last good check-in used is kept (no QIDEACT/QIACT, no new carrier session, no first-lookup
      // miss). Only a missing, stale or reconfigured one is rebuilt.
      issue("AT+QIACT?", 8000);
    } else if (gPdpSub == 3) {
      // A context left from before a network loss or re-attach keeps a stale IP and QIACT
      // then just answers ERROR ("already active"), so DNS and HTTP fail. RAK's own BG77
      // examples start with AT+QIDEACT=1. Drop it, then configure and activate fresh.
      issue("AT+QIDEACT=1", 40000);
    } else {
      copyClip(gSessApn, sizeof(gSessApn), effApn());  // ICCID may have been read since copySess()
      snprintf(gCmd, sizeof(gCmd), "AT+QICSGP=1,1,\"%s\",\"\",\"\",0", gSessApn);
      issue(gCmd, 8000);
    }
  } else if (gStep == 6) issue("AT+QIACT=1", 60000);
  else if (gStep == 7) issue("AT+CGPADDR=1", 8000);
  else if (gStep == 8) issue("AT+QCCID", 5000);
  else if (gStep == 9) issue("AT+QURCCFG=\"urcport\",\"uart1\"", 5000);
  else if (gStep == 10) {
    // Close a half-open listener id before the open. ERROR (nothing open) is fine.
    if (pushCloseCmd(gCmd, sizeof(gCmd)) < 0 || !issue(gCmd, 10000)) {
      gStep = 11;
      startCheckinStep();
    }
  } else if (gStep == 11) {
    if (pushOpenCmd(gCmd, sizeof(gCmd), gPushPort) < 0 || !issueUrc(gCmd, 15000, "+QIOPEN:")) {
      gPushSessTries++;
      gPushUp = 0;
      gPushCloseFirst = 1;
      gPushRetry = millis() + 30000UL;
      gStep = 100;
      gTlsSaw = false;
      startCheckinStep();
    }
  }
}

static void onCheckin(BG77Modem::Status st) {
  if (gStep == 0 && gEdrxSub == 0 && !(st == BG77Modem::Status::Ok && lteEdrxOffText(gModem.response()))) {
    gEdrxSub = 1;  // eDRX not off: write it this once (startCheckinStep re-issues step 0)
    return;
  }
  // Listener open is best-effort. A miss must not fail the check-in.
  // The status JSON is built later, so a socket that opens here is reported up.
  // 9 = URC port, 10 = close a half-open id (result ignored), 11 = open.
  if (gStep == 9 || gStep == 10 || gStep == 11) {
    if (gStep == 9) {
      gPushUrcCfg = 1;
      gStep = (pushSessionPlan(gPushOn, gPushUp, gPushCloseFirst, 1, gPushSessTries) == PUSH_PLAN_CLOSE_OPEN) ? 10 : 11;
    } else if (gStep == 10) {
      gPushUp = 0;
      gPushCloseFirst = 0;
      gStep = 11;
    } else {
      gPushSessTries++;
      PushUrcScan sc;
      pushUrcInit(&sc);
      pushScanUrc(gModem.response(), PUSH_CONN_ID, &sc);
      PushDecide d;
      pushDecide(&sc, &d);
      if (d.up) {
        gPushUp = 1;
        gPushCloseFirst = 0;
        gPushRetry = 0;
        Serial.print("lte push: listening udp ");
        Serial.println((unsigned)gPushPort);
        gStep = 100;
      } else {
        gPushUp = 0;
        gPushCloseFirst = 1;
        if (pushSessionPlan(gPushOn, 0, 1, 1, gPushSessTries) != PUSH_PLAN_NONE) {
          Serial.println("lte push: open failed, close and open again");
          gStep = 10;
        } else {
          Serial.println("lte push: listener did not open");
          gPushRetry = millis() + 30000UL;
          gStep = 100;
        }
      }
    }
    if (gStep == 100) gTlsSaw = false;
    gAtTries = 0;
    return;
  }
  // TLS (step 100) can sit until its own deadline. Any other silence is a dead AT.
  if (gStep != 100 && st == BG77Modem::Status::Timeout) {
    failSession("no AT");
    return;
  }
  if (gStep == 100) {
    // QLTS/CCLK complete as OK. A +QNTP URC is Urc; the following re-read is OK.
    if (st == BG77Modem::Status::Ok || st == BG77Modem::Status::Urc)
      lteCheckinOfferNetTime(gModem.response());
    if (!tlsDriveResult(&gTls, tlsResOf(st), gModem.response())) {
      failSession(gTls.err[0] ? gTls.err : "tls: clock");
      return;
    }
    if (gTls.wait_ms > 0) {
      gWaitUntil = millis() + (uint32_t)gTls.wait_ms;
      gTls.wait_ms = 0;
    }
    return;
  }
  if (gStep == 101) {
    // AT+CMEE=1 is best-effort: a miss must not fail the session.
    gCfgStep++;
    if (gCfgStep >= kHttpCfgN) enterHttpPhase();
    return;
  }
  if (gStep == 1 || gStep == 2 || gStep == 3) noteSignal(gModem.response());
  if (gStep == 4 && st == BG77Modem::Status::Ok) noteModemFw(gModem.response());
  if (gStep == 7) {
    noteSignal(gModem.response());
    gPdpSeq0 = gModem.pdpDeactSeq();  // CGPADDR answered: the context is up now
    if (!gCtxKept) {
      gCtxUpSeq = gPdpSeq0;
      gCtxGoodValid = false;
      copyClip(gCtxApn, sizeof(gCtxApn), gSessApn);
    }
    if (gIp[0] == 0) {
      failSession("no ip");
      return;
    }
  }
  if (gStep == 8) {
    if (st == BG77Modem::Status::Ok) {
      gIccidTries = 0;
      noteIccidFrom(gModem.response());
    } else {
      SimCpinParse p = simParseCpin(gModem.response());
      if (simCmdRetry(p.cme, gIccidTries)) {
        gIccidTries++;
        simTrackNoteCme(&gTrack, p.cme, millis());
        gWaitUntil = millis() + SIM_CPIN_GAP_MS;
        return;
      }
      gIccidTries = 0;
      noteIccidFail(gModem.response());
    }
  } else {
    SimCpinParse p = simParseCpin(gModem.response());
    if (p.cme == 13 || p.cme == 14) {
      if (simCmdRetry(p.cme, gSimCmdTries)) {
        gSimCmdTries++;
        simTrackNoteCme(&gTrack, p.cme, millis());
        gWaitUntil = millis() + SIM_CPIN_GAP_MS;
        return;
      }
      simTrackNoteCme(&gTrack, p.cme, millis());
      failSession("sim failure");
      return;
    }
    gSimCmdTries = 0;
  }
  if (gStep == 5 && gPdpSub == 0) {
    // AT+QIACT? answered. Keep the context when a request worked on it a moment ago and no
    // pdpdeact came since (lteCheckinStartReusesCtx); its QIDEACT/QIACT is what started a 50 s
    // network re-attach on the bench. Else skip the drop when there is none, or drop it, then
    // configure and activate a fresh one.
    bool probed = (st == BG77Modem::Status::Ok);
    bool active = probed && lteCtxActiveText(gModem.response());
    uint32_t now = millis();
    uint16_t seqNow = gModem.pdpDeactSeq();
    copyClip(gSessApn, sizeof(gSessApn), effApn());  // beta.3: ICCID may be known now
    if (lteCheckinStartReusesCtx(active, gCtxGoodValid, gCtxGoodMs, now, gCtxUpSeq, seqNow,
                                 strcmp(gCtxApn, gSessApn) == 0)) {
      Serial.print("lte pdp: keeping context (good ");
      Serial.print((unsigned long)((now - gCtxGoodMs) / 1000UL));
      Serial.println(" s ago, no pdpdeact)");
      gCtxKept = true;
      gPdpSub = 0;
      gStep = 7;  // CGPADDR, then the listener only if it is not up
      return;
    }
    if (active && ltePdpStale(gCtxUpSeq, seqNow)) Serial.println("lte pdp: pdpdeact since the context came up, rebuilding");
    else if (active) Serial.println("lte pdp: context not fresh, rebuilding");
    // The UDP push socket lived on that context; reopen it later in this session.
    gPushUp = 0;
    gPushCloseFirst = 0;
    if (probed && !active) {
      Serial.println("lte pdp: no active context");
      gPdpSub = 1;  // nothing to drop: configure and activate
    } else {
      gPdpSub = 3;  // active but not trusted (or the query failed): drop it first
    }
    return;
  }
  if (gStep == 5 && gPdpSub == 3) {
    gPdpSub = 1;
    return;
  }
  bool requiredFail = (st != BG77Modem::Status::Ok);
  // eDRX off, signal, COPS, CGMR, QCCID, and an already-active QIACT are optional.
  // The clock check (step 100) and CMEE (step 101) return above.
  bool optional = (gStep == 0 || gStep == 2 || gStep == 3 || gStep == 4 || gStep == 6 || gStep == 8);
  if (gStep == 5 && requiredFail) {
    failSession("qicsgp");
    return;
  }
  if (requiredFail && !optional && gStep != 5 && gStep != 7) {
    failSession("checkin at");
    return;
  }
  gPdpSub = 0;
  gStep++;
  if (gStep == 9) {
    // Open the UDP listener before TLS and the status POST when it is not
    // already up. The QIDEACT at step 5 closed it, and its "closed" URC may
    // have marked the id half open: that is closed first (step 10), not left
    // for the idle re-arm, so the status reports the listener as it idles.
    if (pushSessionPlan(gPushOn, gPushUp, gPushCloseFirst, 1, gPushSessTries) == PUSH_PLAN_NONE) {
      gStep = 100;
      gTlsSaw = false;
    }
  }
}

static void sampleBatt(mesh::MainBoard& board, uint32_t now) {
  if (gLastVsample && (uint32_t)(now - gLastVsample) < 30000UL) return;
  gLastVsample = now;
  uint16_t mv = board.getBattMilliVolts();
  if (mv == 0) return;
  gLastMv = mv;
}

static bool checkinDue(uint32_t now) {
  if (gForceCheckin) return true;
  if (gMode == Mode::Off) return false;
  if (!sessionWanted()) return false;
  return due(gNextDue, now);
}

enum : int {
  kPushClose = 1,
  kPushQird = 2,
  kPushUrc = 3,
  kPushGp = 4,
  kPushAct = 5,
  kPushAddr = 6,
  kPushOpen = 7
};

static void pushToIdle() {
  gPhase = Phase::Idle;
  gAwait = false;
  gPushStep = 0;
}

static void admitPushWake() {
  if (!gPushOn || gMode == Mode::Off || !sessionWanted()) return;
  if (!pushAdmit(&gPushLim, millis(), PUSH_MIN_GAP_MS, PUSH_MAX_PER_HOUR)) return;
  gPushWake = 1;
  gForceCheckin = true;
  if (gPhase == Phase::Push) gPushYield = 1;
}

static void applyPushNotes(const char* text) {
  if (!text || !text[0]) return;
  int stat = -1;
  if (pushCeregStat(text, &stat)) {
    gReg = stat;
    gSawReg = true;
    if (stat != 1 && stat != 5) {
      if (gPushUp) gPushCloseFirst = 1;
      gPushUp = 0;
      gIp[0] = 0;
    }
  }
  PushUrcScan sc;
  pushUrcInit(&sc);
  pushScanUrc(text, PUSH_CONN_ID, &sc);
  PushDecide d;
  pushDecide(&sc, &d);
  if (d.up) gPushUp = 1;
  if (d.reopen) {
    gPushUp = 0;
    gPushCloseFirst = 1;
    gPushRetry = 0;
    if (sc.pdp) gIp[0] = 0;
  }
  if (!d.wake) return;
  if (pushNeedsQird(&sc)) {
    gPushNeedQird = 1;
    gPushPendingWake = 1;
    return;
  }
  admitPushWake();
}

static void drainIdleUrc() {
  static char buf[480];
  if (!gModem.takeIdleUrc(buf, sizeof(buf))) return;
  // Report the network dropping the data context, and bench ping results (lte at AT+QPING).
  for (const char* q = buf; q && *q;) {
    const char* e = strpbrk(q, "\r\n");
    size_t n = e ? (size_t)(e - q) : strlen(q);
    bool gipHead = n > 18 && strncmp(q, "+QIURC: \"dnsgip\",", 17) == 0 && q[17] >= '0' && q[17] <= '9';
    if ((n > 7 && strncmp(q, "+QPING:", 7) == 0) || (n > 18 && strncmp(q, "+QIURC: \"pdpdeact\"", 18) == 0) || gipHead) {
      char ln[72];
      if (n >= sizeof(ln)) n = sizeof(ln) - 1;
      memcpy(ln, q, n);
      ln[n] = 0;
      Serial.print("lte urc: ");
      Serial.println(ln);
    }
    if (!e) break;
    q = e + 1;
  }
  applyPushNotes(buf);
}

static void startPushStep() {
  if (gPushYield) {
    gPushYield = 0;
    pushToIdle();
    return;
  }
  if (!gModem.isReady()) {
    if (ltePushSocketLost(modemLink())) gPushUp = 0;
    pushToIdle();
    return;
  }
  if (gPushStep == kPushClose) {
    if (pushCloseCmd(gCmd, sizeof(gCmd)) < 0 || !issue(gCmd, 10000)) {
      gPushRetry = millis() + 30000UL;
      pushToIdle();
    }
    return;
  }
  if (gPushStep == kPushQird) {
    if (pushQirdCmd(gCmd, sizeof(gCmd)) < 0 || !issue(gCmd, 8000)) {
      gPushNeedQird = 0;
      gPushPendingWake = 0;
      pushToIdle();
    }
    return;
  }
  if (gPushStep == kPushUrc) {
    if (!issue("AT+QURCCFG=\"urcport\",\"uart1\"", 5000)) gPushStep = kPushGp;
    return;
  }
  if (gPushStep == kPushGp) {
    snprintf(gCmd, sizeof(gCmd), "AT+QICSGP=1,1,\"%s\",\"\",\"\",0", effApn());
    if (!issue(gCmd, 8000)) {
      gPushRetry = millis() + 30000UL;
      pushToIdle();
    }
    return;
  }
  if (gPushStep == kPushAct) {
    if (!issue("AT+QIACT=1", 20000)) {
      gPushRetry = millis() + 30000UL;
      pushToIdle();
    }
    return;
  }
  if (gPushStep == kPushAddr) {
    if (!issue("AT+CGPADDR=1", 8000)) {
      gPushRetry = millis() + 30000UL;
      pushToIdle();
    }
    return;
  }
  if (gPushStep == kPushOpen) {
    if (pushOpenCmd(gCmd, sizeof(gCmd), gPushPort) < 0 || !issueUrc(gCmd, 15000, "+QIOPEN:")) {
      gPushRetry = millis() + 30000UL;
      gPushCloseFirst = 1;
      pushToIdle();
    }
    return;
  }
  pushToIdle();
}

static void notePushListening() {
  Serial.print("lte push: listening udp ");
  Serial.println((unsigned)gPushPort);
  // No follow-up check-in here: it started a second session right after every finished one,
  // success or failure. Check-ins open the listener again before they report it
  // (steps 10-11, Push* in the HTTP phase), so the next report matches this state.
}

static void onPush(BG77Modem::Status st) {
  if (st == BG77Modem::Status::Timeout && gPushStep != kPushAct && gPushStep != kPushUrc) {
    if (gPushStep == kPushQird) {
      gPushNeedQird = 0;
      gPushPendingWake = 0;
    }
    gPushUp = 0;
    gPushRetry = millis() + 30000UL;
    pushToIdle();
    return;
  }
  if (gPushStep == kPushClose) {
    gPushUp = 0;
    gPushCloseFirst = 0;
    if (!gPushOn) {
      pushToIdle();
      return;
    }
    gPushStep = gPushUrcCfg ? (gIp[0] ? kPushOpen : kPushGp) : kPushUrc;
    return;
  }
  if (gPushStep == kPushQird) {
    gPushNeedQird = 0;
    if (gPushPendingWake) {
      gPushPendingWake = 0;
      admitPushWake();
    }
    if (gPushYield || gForceCheckin) {
      gPushYield = 0;
      pushToIdle();
      return;
    }
    if (!gPushOn || gPushUp) {
      pushToIdle();
      return;
    }
    gPushStep = gPushCloseFirst ? kPushClose : (gPushUrcCfg ? (gIp[0] ? kPushOpen : kPushGp) : kPushUrc);
    return;
  }
  if (gPushStep == kPushUrc) {
    gPushUrcCfg = 1;
    gPushStep = gIp[0] ? kPushOpen : kPushGp;
    return;
  }
  if (gPushStep == kPushGp) {
    if (st != BG77Modem::Status::Ok) {
      gPushRetry = millis() + 30000UL;
      pushToIdle();
      return;
    }
    gPushStep = kPushAct;
    return;
  }
  if (gPushStep == kPushAct) {
    gPushStep = kPushAddr;
    return;
  }
  if (gPushStep == kPushAddr) {
    noteSignal(gModem.response());
    if (!gIp[0]) {
      gPushRetry = millis() + 30000UL;
      pushToIdle();
      return;
    }
    gPushStep = kPushOpen;
    return;
  }
  if (gPushStep == kPushOpen) {
    PushUrcScan sc;
    pushUrcInit(&sc);
    pushScanUrc(gModem.response(), PUSH_CONN_ID, &sc);
    PushDecide d;
    pushDecide(&sc, &d);
    if (d.up) {
      gPushUp = 1;
      gPushCloseFirst = 0;
      gPushRetry = 0;
      notePushListening();
    } else {
      gPushUp = 0;
      gPushCloseFirst = 1;
      gPushRetry = millis() + 30000UL;
    }
    pushToIdle();
    return;
  }
  pushToIdle();
}

static void servicePush(uint32_t now) {
  if (gPhase != Phase::Idle || !gModem.isReady()) {
    if (ltePushSocketLost(modemLink())) gPushUp = 0;
    return;
  }
#if defined(LTE_OTA) && LTE_OTA
  if (gOtaHold) return;
#endif
  if (gReboot || gPowerOff) return;
  bool work = false;
  if (gPushNeedQird) work = true;
  else if (gPushRetry && !due(gPushRetry, now)) work = false;
  else if (!gPushOn && (gPushUp || gPushCloseFirst)) work = true;
  else if (gPushCloseFirst) work = true;
  else if (gPushOn && !gPushUp && (gReg == 1 || gReg == 5)) work = true;
  if (!work) return;
  if (gPushNeedQird) gPushStep = kPushQird;
  else if (gPushCloseFirst || (!gPushOn && gPushUp)) gPushStep = kPushClose;
  else if (!gPushUrcCfg) gPushStep = kPushUrc;
  else if (!gIp[0]) gPushStep = kPushGp;
  else gPushStep = kPushOpen;
  gPhase = Phase::Push;
  gGoal = Goal::None;
  gAwait = false;
}

static void beginDueCheckin() {
  gWakeCode = 0;
  if (gBootWake) gWakeCode = 1;
  if (gLocateWake) gWakeCode = 3;
  if (gPushWake) gWakeCode = 4;
  gPushWake = 0;
  gLocateWake = false;
  gBootWake = false;
  gIdleMv = gLastMv ? gLastMv : 0;
  gLoggedToken = false;
  gLoggedCfg = false;
  gForceCheckin = false;
  if (gModem.isReady()) startCheckinHot();
  else if (gModem.isOff()) startPower(Goal::Checkin);
}

// After lte abort no automatic session starts for 5 min (a user lte checkin starts one at
// once). Without this the pending due time restarted the check-in right after the abort.
static uint32_t gAbortHoldUntil = 0;

static void idleTick(uint32_t now) {
  {
    bool hold = gAbortHoldUntil && (int32_t)(gAbortHoldUntil - now) > 0;
    if (hold && !gForceCheckin) return;
    if (gForceCheckin) gAbortHoldUntil = 0;
  }
  if (gForceCheckin) {
    gForceCheckin = false;
    gNextDue = now ? now : 1;
  }
  if (gUserCheckin && gMode == Mode::Off) {
    gUserCheckin = false;
    lastBegin("checkin", "checkin: FAIL mode off");
  }
  if (gMode != Mode::Off && due(gNextDue, now) && !sessionWanted()) {
    if (gUserCheckin) {
      gUserCheckin = false;
      lastBegin("checkin", "checkin: FAIL not configured");
    }
    if (!gLoggedCfg) {
      Serial.println("lte: not configured (set lte.enroll, or lte.id and lte.token); modem stays on");
      gLoggedCfg = true;
    }
    gNextDue = now + gInterval * 1000UL;
  }

  // Modem stays up and registered even when check-ins are off.
  if (!gModem.isReady()) {
    if (!gModem.isOff()) return;
    if (gMaintainNext && !due(gMaintainNext, now)) return;
    if (checkinDue(now)) beginDueCheckin();
    else startPower(Goal::Maintain);
    return;
  }
  if (gReg != 1 && gReg != 5) {
    if (checkinDue(now)) {
      beginDueCheckin();
      return;
    }
    if (!gMaintainNext || due(gMaintainNext, now)) startMaintainHot();
    return;
  }

  if (gMode != Mode::Off && due(gNextDue, now) && sessionWanted()) {
    beginDueCheckin();
    return;
  }
  if (gReboot || gPowerOff) return;
  if (lteBusy()) return;
  if (gLocReq != LocReq::None) {
    startGpsAuto(GpsRunKind::Locate);
    return;
  }
  bool waitBootCheckin = gGpsWaitBoot && sessionWanted();
  if (waitBootCheckin) {
    servicePush(now);
    return;
  }
  // No automatic or periodic GPS. GPS runs only on request: "lte gps", "lte gps auto", or a
  // portal gps/locate command at check-in (gLocReq above).
  servicePush(now);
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

static bool locRateLimited(uint32_t now) {
  if (gLocEndedMs == 0) return false;
  return (int32_t)(now - gLocEndedMs) < 300000;
}

static bool queueLocate(LocReq src, char* err, size_t errCap) {
  uint32_t now = millis();
  if (lteBatteryBlocksSession(gLastMv, gMinV)) {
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
  // A requested fix is always saved (flash prefs) and reported from storage.
  GpsApplyKind ak = GPS_APPLY_BOOT;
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
  (void)failed;
  gGpsNextMs = 0;  // never schedule another run
  gGpsRetryLeft = 0;
  return;
  /*unreachable legacy schedule below*/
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
  if (wasLocate && req != LocReq::None && !gReboot && !gPowerOff) {
    gForceCheckin = true;
    gLocateWake = true;
    gLocReqJson = req;
  }
}

static bool startGpsAuto(GpsRunKind kind) {
  gGpsCutShort = false;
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

// CFUN=1 before CPIN. CPIN is polled (see benchPump). QSIMDET is before CPIN
// so a "not inserted" result can see whether hot-plug detect is enabled.
static const char* kTestAt[] = {
    "AT",
    "ATI",
    "AT+QGMR",
    "AT+GSN",
    "AT+CFUN=1",
    "AT+QSIMDET?",
    "AT+QSIMSTAT?",
    "AT+CPIN?",
    "AT+QINISTAT",
    "AT+QCCID",
    "AT+CEREG?",
    "AT+CSQ",
    "AT+QCSQ",
    "AT+QCFG=\"iotopmode\"",
    "AT+QCFG=\"band\"",
    "AT+QCFG=\"nwscanseq\"",
    "AT+CFUN?",
};
static const uint16_t kTestTo[] = {
    3000, 5000, 5000, 5000, 15000, 3000, 3000, 5000, 3000, 5000, 5000, 5000, 5000, 8000, 8000, 8000, 5000,
};
static const int kTestN = 17;
static const int kTestCfun = 4;
static const int kTestDet = 5;
static const int kTestStat = 6;
static const int kTestCpin = 7;
static const int kTestIni = 8;
static const int kTestCcid = 9;
static const int kTestCereg = 10;
static const int kTestCsq = 11;
static const int kTestQcsq = 12;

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
  gCpinArmed = false;
  gBenchSim = 0;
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
  gAborting = false;
  gAwait = false;
  gSimCmdTries = 0;
  gIccidTries = 0;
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
             k == BenchKind::At ? "lte at: power on" :
             k == BenchKind::Reset ? "lte modem reset: power on" : "lte test: power on");
  if (!gModem.startPowerOn()) {
    gBench = BenchKind::None;
    return false;
  }
  gSimGateDone = false;
  // Reset owns its wait inside the bench pump, including the 3 s off gap.
  gPhase = (k == BenchKind::Reset) ? Phase::Bench : Phase::Powering;
  return true;
}

static void benchSendN(const char* cmd, uint16_t n, uint32_t timeoutMs) {
  benchPrintCmd(cmd);
  if (!issueN(cmd, n, timeoutMs)) {
    benchPrint("lte: AT send failed");
    gModem.setGnssBias(false);
    endSessionStay();
  }
}

static void benchSend(const char* cmd, uint32_t timeoutMs) {
  if (!cmd) cmd = "";
  benchSendN(cmd, (uint16_t)strlen(cmd), timeoutMs);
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
    case 4: return "CFUN";
    case 5: return "QSIMDET";
    case 6: return "QSIMSTAT";
    case 7: return "CPIN";
    case 8: return "QINISTAT";
    case 9: return "QCCID";
    case 10: return "CEREG";
    case 11: return "CSQ";
    case 12: return "QCSQ";
    case 13: return "IOT(iotopmode)";
    case 14: return "BAND";
    case 15: return "SCANSEQ";
    case 16: return "CFUN?";
    default: return "COPS";
  }
}

static void recordTestStep(int step) {
  size_t cap = 0, sepAt = 0, sepLen = 0;
  char* slot = lastEntryOpen(&cap, &sepAt, &sepLen);
  if (slot) {
    const char* lab = (step == kTestCpin && gCpinMissing) ? "CPIN" : testStepLabel(step);
    int pn = snprintf(slot, cap, "%s=", lab);
    if (pn < 0 || (size_t)pn >= cap) pn = (int)cap > 0 ? (int)cap - 1 : 0;
    slot[pn] = 0;
    respSummary(gModem.response(), slot + pn, cap - (size_t)pn, false);
    if (!slot[pn]) copyClip(slot + pn, cap - (size_t)pn, "OK");
    if (step == kTestCpin && gCpinMissing) {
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
  static char exact[512];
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
    gAtGateNote[0] = 0;
    return;
  }
  gLastBody[0] = 0;
  if (gAtGateNote[0]) lastBodyAdd(gAtGateNote);
  {
    char flap[96];
    if (simTrackFlapLine(&gTrack, millis(), flap, sizeof(flap)) > 0) {
      lastBodyAdd(flap);
      lastBodyAdd(simTrackHint());
    }
  }
  if (exact[0]) lastBodyAdd(exact);
  if (st == BG77Modem::Status::Timeout) lastSetHead("at: %.40s (timeout)", gAtShown[0] ? gAtShown : "AT");
  else lastSetHead("at: %.40s", gAtShown[0] ? gAtShown : "AT");
  gAtGateNote[0] = 0;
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
    gBenchStep = 7;
    return;
  }
  if (step == 7) {
    (void)st;
    gGpsCutShort = false;
    gModem.setGnssBias(false);
    endSessionStay();
  }
}

static void atSendPending() {
  if (!gAtPending[0] || gAtLen == 0) {
    clearAtPending();
    gBenchStep = 2;
    gAtIdleDeadline = millis() + gAtIdleMs;
    return;
  }
  atNoteWaiting(gAtPending);
  if (gAtGateNote[0]) lastBodyAdd(gAtGateNote);
  benchSendN(gAtPending, gAtLen, gAtTimeoutMs);
  gBenchStep = 1;
}

static void atBeginOrGate() {
  if (gAtPending[0] && gAtLen && !gSimGateDone && !atSkipsSimGate(gAtPending, gAtLen)) {
    gSimGateT0 = millis();
    gAtGateNote[0] = 0;
    gBenchStep = 10;
    benchSend("AT+CPIN?", 5000);
    return;
  }
  atSendPending();
}

static void atGateFinish(SimGateAct act, const SimCpinParse* p, uint32_t elapsed) {
  gSimGateDone = true;
  char note[80];
  unsigned sec = (unsigned)(elapsed / 1000u);
  unsigned tenths = (unsigned)((elapsed % 1000u) / 100u);
  if (act == SIM_GATE_READY) {
    snprintf(note, sizeof(note), "SIM ready after %u.%u s", sec, tenths);
  } else {
    const char* stt = "not ready";
    if (act == SIM_GATE_MISSING) stt = "not inserted";
    else if (act == SIM_GATE_PIN) stt = "pin";
    else if (act == SIM_GATE_PUK) stt = "puk";
    int cme = p ? p->cme : -1;
    if (cme >= 0)
      snprintf(note, sizeof(note), "SIM %s after %u.%u s (CME %d)", stt, sec, tenths, cme);
    else
      snprintf(note, sizeof(note), "SIM %s after %u.%u s", stt, sec, tenths);
  }
  copyClip(gAtGateNote, sizeof(gAtGateNote), note);
  Serial.print("lte at: ");
  Serial.println(gAtGateNote);
  atSendPending();
}

static void resetSucceed(const char* how) {
  char head[96];
  snprintf(head, sizeof(head), "modem reset: %.40s", how ? how : "back");
  lastSetHead("%s", head);
  gSimGateDone = false;
  gCpinArmed = false;
  Serial.print("lte modem reset: ");
  Serial.println(how ? how : "back");
  // CFUN=1,1 drops the registration. Bring CEREG back; do not power off.
  gReg = -1;
  gSawReg = false;
  gModemFault = 0;
  endSessionStay();
  if (gModem.isReady()) startMaintainHot();
}

static void resetFail(const char* why) {
  char head[96];
  snprintf(head, sizeof(head), "modem reset: %.48s", why ? why : "no answer");
  lastSetHead("%s", head);
  gSimGateDone = false;
  Serial.print("lte modem reset: ");
  Serial.println(why ? why : "no answer");
  gModemFault = 1;
  schedulePowerRetry();
  if (gModem.isOff()) gModem.startPowerOn();
  endSessionStay();
}

static void resetPump(bool have, BG77Modem::Status st) {
  uint32_t now = millis();
  if (gResetStep == 0) {
    if (!gModem.isReady()) return;
    gModem.expectReboot();
    gSimGateDone = false;
    gCpinArmed = false;
    gResetLeft = 0;
    gResetProbing = 0;
    gResetProbeOk = 0;
    gResetT0 = now;
    gResetStep = 1;
    benchSend("AT+CFUN=1,1", 15000);
    return;
  }
  if (gResetStep == 2) {
    // Recover cycle is off-pulse, 3 s gap, on-pulse, then RDY. It never parks in Off.
    if (gModem.isReady()) {
      resetSucceed("power cycle");
      return;
    }
    if ((uint32_t)(now - gResetT0) > 45000u) resetFail("power cycle failed");
    return;
  }
  if (!gModem.isReady()) gResetLeft = 1;
  if (have && gResetProbing) {
    gResetProbing = 0;
    if (st == BG77Modem::Status::Ok) gResetProbeOk = 1;
  }
  int sawRdy = gModem.gotRdy() ? 1 : 0;
  int atOk = (gResetLeft && gResetProbeOk) ? 1 : 0;
  int cycled = (gResetStep == 3) ? 1 : (gResetCycled ? 1 : 0);
  int d = modemResetDecide(sawRdy, atOk, (uint32_t)(now - gResetT0), cycled);
  if (d == 1) {
    if (gModem.isReady()) resetSucceed(gResetStep == 3 ? "power cycle" : "back");
    return;
  }
  if (d == 0) {
    if (gResetLeft && gModem.isReady() && !sawRdy && !gResetProbing && !gResetProbeOk && !gAwait) {
      gResetProbing = 1;
      benchSend("AT", 3000);
    }
    return;
  }
  if (d == 2) {
    gResetCycled = 1;
    gResetProbing = 0;
    gResetProbeOk = 0;
    gResetLeft = 0;
    gResetT0 = now;
    gResetStep = 2;
    Serial.println("lte modem reset: PWRKEY cycle");
    gModem.startRecoverCycle();
    return;
  }
  resetFail("no answer");
}

static void benchPump(bool have, BG77Modem::Status st) {
  if (gBench == BenchKind::Reset) {
    resetPump(have, st);
    return;
  }

  if (have && st == BG77Modem::Status::PowerDown) {
    // Driver is already in the off-gap and will pulse PWRKEY back on.
    benchPrint("lte: POWERED DOWN, powering back on");
    gModem.setGnssBias(false);
    gSimGateDone = false;
    clearAtPending();
    gAwait = false;
    gReg = -1;
    gSawReg = false;
    gBench = BenchKind::None;
    gGoal = Goal::None;
    gPhase = Phase::Idle;
    if (!gMaintainNext) {
      uint32_t t = millis() + MODEM_POWER_RETRY_MS;
      gMaintainNext = t ? t : 1;
    }
    return;
  }

  if (gBench == BenchKind::At) {
    if (gBenchStep == 10 && !have) {
      benchSend("AT+CPIN?", 5000);
      return;
    }
    if (gBenchStep == 10 && have) {
      ensureSnap();
      gGateCpin = simParseCpin(gModem.response());
      simTrackOnCpin(&gTrack, &gGateCpin, millis());
      simSnapSetCpin(&gSnap, &gGateCpin);
      uint32_t elapsed = (uint32_t)(millis() - gSimGateT0);
      SimGateAct act = simGateAct(&gGateCpin, -1, elapsed);
      if (act == SIM_GATE_WAIT) {
        gBenchStep = 11;
        return;
      }
      atGateFinish(act, &gGateCpin, elapsed);
      return;
    }
    if (gBenchStep == 11 && !have) {
      benchSend("AT+QINISTAT", 3000);
      return;
    }
    if (gBenchStep == 11 && have) {
      int qini = -1;
      if (simParseQinistat(gModem.response(), &qini)) {
        ensureSnap();
        gSnap.qini = qini;
      }
      uint32_t elapsed = (uint32_t)(millis() - gSimGateT0);
      SimGateAct act = simGateAct(&gGateCpin, qini, elapsed);
      if (act == SIM_GATE_WAIT) {
        gWaitUntil = millis() + SIM_CPIN_GAP_MS;
        gBenchStep = 10;
        return;
      }
      atGateFinish(act, &gGateCpin, elapsed);
      return;
    }
    if (gBenchStep == 0 && !have) {
      atBeginOrGate();
      return;
    }
    if (gBenchStep == 1 && have) {
      benchPrintResp(gModem.response());
      atNoteResult(st);
      clearAtPending();
      gBenchStep = 2;
      gAtIdleDeadline = millis() + gAtIdleMs;
      return;
    }
    if (gBenchStep == 2) {
      if (gAtPending[0]) {
        atBeginOrGate();
        return;
      }
      if ((int32_t)(millis() - gAtIdleDeadline) >= 0) {
        char line[96];
        if (lteIdleOffLine(gAtIdleMs / 1000UL, line, sizeof(line)) < 0) {
          copyClip(line, sizeof(line), "modem stays on: idle timeout");
        }
        benchPrint(line);
        lastBegin("at", line);
        clearAtPending();
        endSessionStay();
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
        if (gGpsCutShort && gGpsAuto) {
          gGpsCutShort = false;
          if (!gGpsFix) gpsAutoNote(LocRes::Aborted, "gps: stopped for check-in");
          benchPrint("lte gps: stopped for check-in");
          gBenchStep = 6;
          return;
        }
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
      if (gBenchStep == 7) {
        // Give the RF back to LTE (step 3 set GNSS priority).
        benchSend("AT+QGPSCFG=\"priority\",1", 8000);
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
    if (gBenchSim == 1) {
      benchSend("AT+QSIMDET=0,0", 3000);
      return;
    }
    if (gBenchSim == 2) {
      gModem.expectReboot();
      gSimGateDone = false;
      benchSend("AT+CFUN=1,1", 15000);
      return;
    }
    const char* cmd = testCmdAt(gBenchStep);
    if (!cmd) {
      endSessionStay();
      return;
    }
    if (gBenchStep == kTestCpin && !gCpinArmed) {
      gCpinT0 = millis();
      gCpinArmed = true;
    }
    benchSend(cmd, testCmdTo(gBenchStep));
    return;
  }
  if (gBenchSim == 1) {
    benchPrintResp(gModem.response());
    gSimDetTried = true;
    gBenchSim = 0;
    if (st == BG77Modem::Status::Ok) {
      simMarkDetOff();
      gBenchSim = 2;
    } else {
      gBenchStep = kTestCpin + 1;
    }
    return;
  }
  if (gBenchSim == 2) {
    benchPrintResp(gModem.response());
    gSimRebooted = true;
    gBenchSim = 0;
    gCpinArmed = false;
    gBenchStep = kTestCpin;
    if (st == BG77Modem::Status::Ok || st == BG77Modem::Status::Timeout) {
      gModem.armRebootWait();
      gPhase = Phase::Powering;
      gAwait = false;
      gSessionT0 = millis();
    }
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
  if (gBenchStep == kTestDet) noteDetFrom(gModem.response());
  if (gBenchStep == kTestStat) noteStatFrom(gModem.response());
  if (gBenchStep == kTestIni) noteQiniFrom(gModem.response());
  if (gBenchStep == kTestStat || gBenchStep == kTestIni || gBenchStep == kTestCcid) {
    if (st == BG77Modem::Status::Ok) gSimCmdTries = 0;
    else if (retrySimQuery(gModem.response())) return;
    else if (gBenchStep == kTestCcid) noteIccidFail(gModem.response());
  }
  if (gBenchStep == kTestCcid && st == BG77Modem::Status::Ok) noteIccidFrom(gModem.response());
  if (gBenchStep == kTestIni) {
    int qini = -1;
    if (simParseQinistat(gModem.response(), &qini) && strcmp(gSnap.state, "pin") != 0 &&
        strcmp(gSnap.state, "puk") != 0 && simQiniCpinReady(qini) && strcmp(gSnap.state, "ready") != 0) {
      SimCpinParse ready;
      ready.kind = SIM_CPIN_READY;
      ready.cme = gSnap.cme;
      simSnapSetCpin(&gSnap, &ready);
      simTrackOnCpin(&gTrack, &ready, millis());
      gCpinMissing = false;
      benchPrint("SIM ready");
    }
  }
  if (gBenchStep == kTestCereg) {
    int reg = ceregStat(gModem.response());
    if (reg >= 0) {
      gReg = reg;
      gSawReg = true;
    }
  }
  if (gBenchStep == kTestCsq || gBenchStep == kTestQcsq) noteSignal(gModem.response());
  if (gBenchStep == kTestCpin) {
    ensureSnap();
    SimCpinParse p = simParseCpin(gModem.response());
    simTrackOnCpin(&gTrack, &p, millis());
    uint32_t elapsed = gCpinArmed ? (uint32_t)(millis() - gCpinT0) : 0;
    if (p.kind != SIM_CPIN_READY && p.kind != SIM_CPIN_PIN && p.kind != SIM_CPIN_PUK &&
        simCpinAgain(p.kind, elapsed)) {
      simSnapSetCpin(&gSnap, &p);
      gWaitUntil = millis() + SIM_CPIN_GAP_MS;
      return;
    }
    SimCpinParse shown = p;
    if (p.kind != SIM_CPIN_READY && p.kind != SIM_CPIN_PIN && p.kind != SIM_CPIN_PUK &&
        p.kind != SIM_CPIN_MISSING)
      shown.kind = SIM_CPIN_RETRY;
    simSnapSetCpin(&gSnap, &shown);
    gCpinMissing = (shown.kind == SIM_CPIN_MISSING);
    if (shown.kind == SIM_CPIN_READY) benchPrint("SIM ready");
    else if (shown.kind == SIM_CPIN_PIN) benchPrint("SIM PIN locked (not trying a PIN)");
    else if (shown.kind == SIM_CPIN_PUK) benchPrint("SIM PUK locked (not trying a PIN)");
    else if (shown.kind == SIM_CPIN_MISSING) {
      char line[180];
      if (simMissingUserLine(shown.cme, line, sizeof(line)) > 0) benchPrint(line);
    } else {
      char line[64];
      if (shown.cme < 0) snprintf(line, sizeof(line), "SIM not ready");
      else snprintf(line, sizeof(line), "SIM not ready (CME %d)", shown.cme);
      benchPrint(line);
    }
    recordTestStep(gBenchStep);
    gBenchTries = 0;
    if (shown.kind == SIM_CPIN_MISSING && simWantClear(SIM_CPIN_MISSING) && !gSimRebooted) {
      gBenchSim = 1;
      return;
    }
    gBenchStep++;
    if (gBenchStep >= testCmdCount()) endSessionStay();
    return;
  }
  (void)kTestCfun;
  recordTestStep(gBenchStep);
  gBenchStep++;
  gBenchTries = 0;
  if (gBenchStep >= testCmdCount()) endSessionStay();
}

static void pump(mesh::MainBoard& board) {
  gBoard = &board;
  gModem.poll();
  uint32_t now = millis();
  sampleBatt(board, now);

  if (gPhase == Phase::Shutting) {
    // Nothing enters Shutting anymore. If it does, leave the modem up.
    endSessionStay();
    return;
  }

  if (gGoal == Goal::Checkin && gPhase != Phase::Shutting && gPhase != Phase::Bench &&
      (uint32_t)(now - gSessionT0) > kSessionMs) {
    failSession("session timeout");
    return;
  }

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
        schedulePowerRetry();
        if (gModem.isOff()) gModem.startPowerOn();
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
  if (gPhase == Phase::Push) {
    if (!have) {
      if (gWaitUntil == 0) startPushStep();
      return;
    }
    onPush(st);
    if (gPhase == Phase::Push && !gAwait && gWaitUntil == 0) startPushStep();
    return;
  }
  if (gPhase == Phase::Http) {
    if (!have) {
      if (gHsub == HSub::DnsPause) {
        gHsub = HSub::Prep;
      } else if (gHsub == HSub::Prep) {
        gPrepHold = false;
        if (lteHttpPhaseDone(gHttpPhase)) {
          httpFinished();
          return;
        }
        if (!gRegChecked) {
          // Before the first request: is the modem registered? If not, wait for the network and
          // rebuild the context instead of sending into a 90 s timeout.
          gRegChecked = true;
          gPdpPrecheck = true;
          gPdpRegWaits = 0;
          gHsub = HSub::PdpReg;
          return;
        }
        if (ltePdpStale(gPdpSeq0, gModem.pdpDeactSeq())) {
          // The network dropped the context (+QIURC "pdpdeact") after it came up: rebuild now, no
          // DNS round into a dead context.
          Serial.println("lte pdp: pdpdeact before the request, rebuilding (no dns)");
          if (startPdpRebuild("pdpdeact")) return;
          gPdpSeq0 = gModem.pdpDeactSeq();  // no rebuild left: try the request as it is
        }
        if (!gDnsSettled) {
          // Let the context settle before the first lookup.
          gDnsSettled = true;
          gWaitUntil = millis() + 2000UL;
          gHsub = HSub::DnsPause;
          return;
        }
        if (pushReopenInHttp()) return;
        if (!prepHttp() && gPhase == Phase::Http) {
          failSession("http build");
        }
      } else if (gHsub == HSub::PdpReg) {
        gHsub = issue("AT+CEREG?", 5000) ? HSub::PdpRegWait : HSub::PdpAtt;
      } else if (gHsub == HSub::PdpAtt) {
        gHsub = issue("AT+CGATT?", 8000) ? HSub::PdpAttWait : HSub::PdpDeact;
      } else if (gHsub == HSub::PdpProbe) {
        gHsub = issue("AT+QIACT?", 8000) ? HSub::PdpProbeWait : HSub::PdpDeact;
      } else if (gHsub == HSub::PdpAttSet) {
        gHsub = issue("AT+CGATT=1", 60000) ? HSub::PdpAttSetWait : HSub::PdpDeact;
      } else if (gHsub == HSub::PdpDeact) {
        // QIDEACT closes the UDP listener with the context. It is opened again
        // (Push* below) before the next request, so the status stays truthful.
        gPushUp = 0;
        gPushCloseFirst = 0;
        gHsub = issue("AT+QIDEACT=1", 40000) ? HSub::PdpDeactWait : HSub::PdpAct;
      } else if (gHsub == HSub::PushClose) {
        gHsub = (pushCloseCmd(gCmd, sizeof(gCmd)) >= 0 && issue(gCmd, 10000)) ? HSub::PushCloseWait : HSub::PushOpen;
      } else if (gHsub == HSub::PushOpen) {
        if (pushOpenCmd(gCmd, sizeof(gCmd), gPushPort) >= 0 && issueUrc(gCmd, 15000, "+QIOPEN:")) {
          gHsub = HSub::PushOpenWait;
        } else {
          gPushSessTries++;
          gPushUp = 0;
          gPushCloseFirst = 1;
          gPushRetry = millis() + 30000UL;
          gHsub = HSub::Prep;
        }
      } else if (gHsub == HSub::PdpAct) {
        gHsub = issue("AT+QIACT=1", 60000) ? HSub::PdpActWait : HSub::PdpQ;
      } else if (gHsub == HSub::PdpQ) {
        gHsub = issue("AT+QIACT?", 8000) ? HSub::PdpQWait : HSub::Prep;
      }
      return;
    }
    httpOnResult(st);
    if (gPhase == Phase::Http && !gAwait && gHsub == HSub::Prep && gPrepHold) {
      gPrepHold = false;  // the next pass runs the Prep branch (registration check, settle, request)
    } else if (gPhase == Phase::Http && !gAwait && gHsub == HSub::Prep) {
      if (lteHttpPhaseDone(gHttpPhase)) httpFinished();
      else if (!prepHttp() && gPhase == Phase::Http) {
        failSession("http build");
      }
    }
    return;
  }
  if (gPhase == Phase::Bench) {
    benchPump(have, st);
  }
}

static int snapCpinKind() {
  if (!gSnap.state[0] || strcmp(gSnap.state, "unknown") == 0) return MODEM_CPIN_NONE;
  if (strcmp(gSnap.state, "ready") == 0) return MODEM_CPIN_READY;
  if (strcmp(gSnap.state, "not inserted") == 0) return MODEM_CPIN_MISSING;
  if (strcmp(gSnap.state, "pin") == 0) return MODEM_CPIN_PIN;
  if (strcmp(gSnap.state, "puk") == 0) return MODEM_CPIN_PUK;
  if (strcmp(gSnap.state, "not ready") == 0) return MODEM_CPIN_RETRY;
  return MODEM_CPIN_ERROR;
}

// reportOff is always 0. A failed recover is Error, and idle retries power-on.
static uint8_t currentModemReport() {
  snapFromSession();
  int cereg = modemReportCereg(gSawReg ? 1 : 0, gReg, gSnap.cereg, gModemFault);
  return modemReportState(gModem.isOff() ? 1 : 0, gModem.isReady() ? 1 : 0, snapCpinKind(), cereg,
                          gModemFault, 0);
}

bool lteCheckinTelemSnapshot(LteTelemSnapshot* out) {
  // RAM reads only. Does not power the modem or send AT.
  if (!out) return false;
  memset(out, 0, sizeof(*out));
  out->csq = gCsq;
  out->modem = currentModemReport();
  out->have_checkin = gHaveCheckin;
  if (gHaveCheckin) out->checkin_age_s = (uint32_t)((millis() - gLastOkMs) / 1000UL);
  out->fails = gFailCount;
  out->batt_low = false;
  out->gps_valid = gExactValid && gpsCoordValid(gExactLat, gExactLon);
  out->gps_lat = gExactLat;
  out->gps_lon = gExactLon;
  out->gps_alt = gExactAlt;
  return true;
}

void lteCheckinShutdownModem() {
  // Board SYSTEMOFF. Do not send QPOWD and do not pulse PWRKEY.
  // The next boot probes AT before any on-pulse. GNSS bias only.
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

// ---- Breadcrumb: survives NVIC_SystemReset in a 64-byte window beside the OTA record
// (boards/nrf52840_s140_v6_ota.ld). RAM only, no flash writes. Written every loop pass and
// before each AT command, printed at boot as "lte crumb: prev ..." and by "lte crumb".
struct LteCrumb {
  uint32_t magic, boots, ms, loopMs, loops;
  uint8_t phase, step, hsub, hphase, push, gnss, where, gps;
  uint16_t stkMin, aux;
  char at[16];
};
static const uint32_t kCrumbMagic = 0x4C435242UL;  // "LCRB"
extern "C" {
__attribute__((section(".persistent_crumb"), used)) LteCrumb g_lte_crumb;
}
static LteCrumb gPrevCrumb;
static bool gHavePrevCrumb = false;
static uint32_t gResetReas = 0;
static bool gCrumbPrinted = false;

static void crumbTouch(uint8_t where) {
  LteCrumb& c = g_lte_crumb;
  if (c.magic != kCrumbMagic) return;
  uint32_t now = millis();
  c.ms = now;
  c.where = where;
  c.phase = (uint8_t)gPhase;
  c.step = (uint8_t)gStep;
  c.hsub = (uint8_t)gHsub;
  c.hphase = (uint8_t)gHttpPhase;
  c.push = (uint8_t)gPushStep;
  c.gnss = gGnssSub;
  c.gps = (uint8_t)((gGpsFix ? 1 : 0) | (gGpsAuto ? 2 : 0) | (gBench == BenchKind::Gps ? 4 : 0));
  if (where == 1) {
    c.loopMs = now;
    c.loops++;
    uint16_t hw = (uint16_t)uxTaskGetStackHighWaterMark(NULL);  // words never used, loop task
    if (c.stkMin == 0xFFFF || hw < c.stkMin) c.stkMin = hw;
  }
}

static void crumbAt(const char* cmd) {
  LteCrumb& c = g_lte_crumb;
  if (c.magic != kCrumbMagic) return;
  size_t i = 0;
  if (cmd) {
    for (; i < sizeof(c.at) - 1 && cmd[i] && cmd[i] != '\r' && cmd[i] != '\n'; i++) c.at[i] = cmd[i];
  }
  c.at[i] = 0;
  crumbTouch(20);
}

static void crumbInit() {
  gResetReas = NRF_POWER->RESETREAS;
  LteCrumb& c = g_lte_crumb;
  if (c.magic == kCrumbMagic) {
    gPrevCrumb = c;
    gHavePrevCrumb = true;
    c.boots++;
  } else {
    memset(&c, 0, sizeof(c));
    c.magic = kCrumbMagic;
    c.boots = 1;
    gHavePrevCrumb = false;
  }
  c.loops = 0;
  c.stkMin = 0xFFFF;
  c.at[0] = 0;
  c.where = 0;
}

static void crumbPrint(const char* tag, const LteCrumb& c, uint32_t now) {
  Serial.print("lte crumb: ");
  Serial.print(tag);
  Serial.print(" boot=");
  Serial.print((unsigned long)c.boots);
  Serial.print(" ph=");
  Serial.print((unsigned)c.phase);
  Serial.print(" step=");
  Serial.print((unsigned)c.step);
  Serial.print(" hsub=");
  Serial.print((unsigned)c.hsub);
  Serial.print(" hp=");
  Serial.print((unsigned)c.hphase);
  Serial.print(" push=");
  Serial.print((unsigned)c.push);
  Serial.print(" gnss=");
  Serial.print((unsigned)c.gnss);
  Serial.print(" gps=");
  Serial.print((unsigned)c.gps);
  Serial.print(" where=");
  Serial.print((unsigned)c.where);
  Serial.print(" at=");
  Serial.print(c.at);
  Serial.print(" t=");
  Serial.print((unsigned long)c.ms);
  Serial.print(" loop=");
  Serial.print((unsigned long)c.loopMs);
  Serial.print(" loops=");
  Serial.print((unsigned long)c.loops);
  Serial.print(" stkmin=");
  Serial.print((unsigned)c.stkMin);
  if (now) {
    Serial.print(" now=");
    Serial.print((unsigned long)now);
  }
  Serial.println();
}

static void crumbPrintAll() {
  if (gHavePrevCrumb) crumbPrint("prev", gPrevCrumb, 0);
  else Serial.println("lte crumb: prev none (power-on)");
  Serial.print("lte crumb: resetreas=0x");
  Serial.println((unsigned long)gResetReas, HEX);
  crumbPrint("now", g_lte_crumb, millis());
}

void lteCheckinBegin(Adafruit_LittleFS* fs, const char* meshVersion) {
  gFs = fs;
  if (meshVersion && meshVersion[0]) copyClip(gMeshVer, sizeof(gMeshVer), meshVersion);
  crumbInit();
  loadCfg();
  loadPending();
  // Fast SIM retries are measured from boot until an lte.* change moves the epoch.
  gSimFastEpoch = millis();
  ensureSnap();
  simTrackInit(&gTrack);
  gModem.begin();
  uint32_t now = millis();
  // Pending enroll (key stored, no token) tries about 10 s after boot.
  // A real token keeps the 60 s first delay. GPS stays on the 60 s + 30 s schedule.
  gNextDue = now + lteBootDelayMs(enrollPending() ? 1 : 0);
  gGpsWaitBoot = false;
  gGpsSchedKind = GpsRunKind::Locate;
  gGpsRetryLeft = 0;
  gGpsNextMs = 0;
  gPhase = Phase::Idle;
  // due(0) is false. Arm a register pass now, including mode off and unconfigured.
  gMaintainNext = now ? now : 1;
  Serial.println("lte: check-in armed");
  Serial.println(gTlsVerify ? "lte: TLS verify" : "lte: TLS off");
  Serial.println(ltePowerLine());
  if (!sessionWanted()) {
    Serial.println("lte: not configured (set lte.enroll, or lte.id and lte.token); modem stays on");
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
  return gPhase != Phase::Idle;
}


void lteCheckinLoop(mesh::MainBoard& board) {
  gBoard = &board;
  // The TLS task owns the modem UART until it finishes.
  if (tlsSockActive()) return;
  if (gTlsPending && gTlsJob.done) {
    gTlsPending = false;
    tlsDeliver();
  }
  crumbTouch(1);
  if (!gCrumbPrinted && millis() > 8000UL) {
    gCrumbPrinted = true;
    crumbPrintAll();
  }
  // A reboot or power cycle drops the UDP socket. Re-arm once the modem is Ready.
  // An AT command in flight (driver busy) is not a power cycle: the socket stays up.
  if (ltePushSocketLost(modemLink())) gPushUp = 0;
#if defined(LTE_OTA) && LTE_OTA
  lteOtaNoteBoard(&board);
  if (lteOtaBusy()) {
    lteOtaLoop();
    if (lteOtaBusy()) return;
  }
  // A portal update check/start that arrived during the last check-in.
  if (gPhase == Phase::Idle && lteOtaDeferredPending() && lteOtaRunDeferred()) return;
  // Hold only blocks the next command from starting over a UFS session.
  // Expiry does not power the modem off. startPowerOn probes AT first.
  if (gOtaHold && gPhase == Phase::Idle && !lteOtaBusy()) {
    gModem.poll();
    drainIdleUrc();
    sampleBatt(board, millis());
    if (!gModem.isOff() && (int32_t)(gOtaHoldUntil - millis()) > 0) return;
    gOtaHold = false;
    if (gModem.isOff()) {
      schedulePowerRetry();
      gModem.startPowerOn();
    }
  }
#endif
  if (gPhase == Phase::Idle) {
    gModem.poll();
    crumbTouch(2);
    drainIdleUrc();
    crumbTouch(3);
    sampleBatt(board, millis());
    crumbTouch(4);
    idleTick(millis());
    crumbTouch(5);
  } else {
    pump(board);
    crumbTouch(6);
    drainIdleUrc();
    crumbTouch(7);
  }
  crumbTouch(9);
}

static bool putReply(char* reply, const char* s) {
  if (!reply) return true;
  // 159 chars + NUL. Single line, printable ASCII.
  sanitizeInto(reply, 160, s ? s : "");
  return true;
}

#if defined(LTE_OTA) && LTE_OTA
static const int kHelpOta = 1;
#else
static const int kHelpOta = 0;
#endif

static const char* modeName() {
  if (gMode == Mode::Off) return "off";
  return "periodic";
}

static const char* runName() { return busyWord(); }

static const char* modemName() { return modemReportWord(currentModemReport()); }

static void printLteHelp() {
  Serial.println("lte commands:");
  int n = 0;
  const LteCliRow* rows = lteCliRows(&n);
  for (int i = 0; i < n; i++) {
    if (!rows[i].help) continue;
#if !defined(LTE_OTA) || !LTE_OTA
    if (rows[i].page == 3) continue;
#endif
    Serial.print("  ");
    Serial.println(rows[i].help);
  }
  Serial.println("  Commands are fetched only at check-in. lte.push is serial or mesh admin.");
  Serial.println("  With lte.push on, a SIM cloud message runs that check-in right away.");
}

static bool replyHelp(char* reply, bool remote, int page) {
  if (!remote) printLteHelp();
  return putReply(reply, page == 2 ? lteCliHelpPage2() : lteCliHelpPage1(kHelpOta));
}

static bool replyStatus(char* reply) {
  // Cached last session. Does not power the modem.
  snapFromSession();
  char line[220];
  const char* cfg = configured() ? "yes" : (enrollPending() ? "enr" : "no");
  long nextSec = -1;
  if (sessionWanted() && gNextDue) {
    nextSec = (long)((int32_t)(gNextDue - millis()) / 1000L);
    if (nextSec < 0) nextSec = 0;
  }
  char cme[16];
  if (gSnap.cme < 0) copyClip(cme, sizeof(cme), "-");
  else snprintf(cme, sizeof(cme), "%d", gSnap.cme);
  char reg[16];
  if (gSnap.cereg < 0) copyClip(reg, sizeof(reg), "-");
  else snprintf(reg, sizeof(reg), "%d", gSnap.cereg);
  const char* icc = gSnap.iccid4[0] ? gSnap.iccid4 : "-";
  // Battery and TLS stay on the USB dump so sim/cme/icc/reg fit in 159 chars.
  // icc is the last 4. The full ICCID is printed only on USB serial.
  snprintf(line, sizeof(line),
           "mode=%.9s int=%lu cfg=%.3s modem=%.10s run=%.8s enroll=%.8s last=%.12s fails=%u next=%ld csq=%d sim=%.4s cme=%s icc=%.4s reg=%s",
           modeName(), (unsigned long)gInterval, cfg, modemName(), runName(), enrollStateWord(),
           gLastResult[0] ? gLastResult : "none", (unsigned)gFailCount, nextSec, gCsq,
           simSnapShort(&gSnap), cme, icc, reg);
  char joined[160];
  simStatusJoin(line, &gTrack, millis(), joined, sizeof(joined));
  lteStatusAddPower(joined, sizeof(joined));
  pushStatusAppend(joined, sizeof(joined), gPushUp ? 1 : 0, gPushPort);
  return putReply(reply, joined);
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
  const char* mode = modeName();
  const char* mst = modemName();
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
  if (configured()) Serial.println("yes");
  else if (enrollPending()) Serial.println("enroll");
  else Serial.println("no");
  Serial.print("  enroll: ");
  Serial.println(enrollStateWord());
  Serial.print("  loc: ");
  Serial.println(lteLocName(gLocPol));
  printApnStatus();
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
  else if (!sessionWanted()) Serial.println("not configured");
  else {
    Serial.print((long)next);
    Serial.println(" s");
  }
  Serial.print("  modem: ");
  Serial.println(mst);
  Serial.print("  ");
  Serial.println(ltePowerLine());
  Serial.print("  run: ");
  Serial.println(runName());
  snapFromSession();
  Serial.print("  csq: ");
  Serial.print(gCsq);
  Serial.print("  imei: ");
  Serial.println(gImei[0] ? gImei : "(none)");
  {
    static char lines[280];
    if (simFormatLines(&gSnap, lines, sizeof(lines)) > 0) {
      char* p = lines;
      while (*p) {
        char* nl = strchr(p, '\n');
        if (nl) *nl = 0;
        Serial.print("  ");
        Serial.println(p);
        if (!nl) break;
        p = nl + 1;
      }
    }
  }
  Serial.print("  iccid: ");
  if (gIccid[0]) {
    Serial.print("..");
    Serial.print(gSnap.iccid4);
    if (gTrack.iccidMs) {
      uint32_t age = (uint32_t)(millis() - gTrack.iccidMs) / 1000UL;
      Serial.print("  age ");
      Serial.print((unsigned long)age);
      Serial.print(" s");
    }
    Serial.println();
  } else {
    Serial.println("(none)");
  }
  Serial.print("  sim fails: ");
  Serial.println((unsigned)gTrack.failCount);
  if (gTrack.lastReadyMs) {
    uint32_t ago = (uint32_t)(millis() - gTrack.lastReadyMs) / 1000UL;
    Serial.print("  sim ready: ");
    Serial.print((unsigned long)ago);
    Serial.println(" s ago");
  }
  if (gTrack.cme >= 0) {
    Serial.print("  sim cme: ");
    Serial.println(gTrack.cme);
  }
  if (gIccidNote[0]) {
    Serial.print("  ");
    Serial.println(gIccidNote);
  }
  {
    char flap[96];
    if (simTrackFlapLine(&gTrack, millis(), flap, sizeof(flap)) > 0) {
      Serial.print("  ");
      Serial.println(flap);
      Serial.print("  ");
      Serial.println(simTrackHint());
    }
  }
  Serial.print("  simdet pref: ");
  Serial.println(simDetName(gSimDet));
  if (gSimDetNote) Serial.println("  SIM detect disabled; modem reboot needed");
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
  Serial.print("  minv: ");
  Serial.print((unsigned)gMinV);
  Serial.println(" mV (ignored)");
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
  {
    char pf[24];
    if (pushStatusField(pf, sizeof(pf), gPushUp ? 1 : 0, gPushPort) > 0) {
      Serial.print("  push: ");
      Serial.println(pf);
    }
  }
}

static bool queueAtCmd(const char* cmd, uint32_t timeoutMs, char* reply) {
  AtUser u;
  atCopyTyped(cmd, &u);
  if (!u.ok) {
    if (u.tooLong) return putReply(reply, "Err - AT too long");
    return putReply(reply, "Err - empty AT");
  }
  if (timeoutMs < 1000) timeoutMs = 1000;
  if (timeoutMs > 180000) timeoutMs = 180000;
  if (lteBusy() && !atIdle()) return putReply(reply, "Err - lte busy");
  gAtTimeoutMs = timeoutMs;
  memcpy(gAtPending, u.text, u.len);
  gAtPending[u.len] = 0;
  gAtLen = u.len;
  atNoteWaiting(gAtPending);
  if (atIdle()) {
    gAtIdleDeadline = millis() + gAtIdleMs;
    return putReply(reply, "OK sent - read: lte last");
  }
  if (!startBench(BenchKind::At)) {
    clearAtPending();
    lastSetHead("at: %.40s (fail)", gAtShown[0] ? gAtShown : "AT");
    return putReply(reply, "Err - power on");
  }
  return putReply(reply, "OK sent - read: lte last");
}

static bool startModemReset(char* reply) {
  gSimGateDone = false;
  gCpinArmed = false;
  gSimSub = 0;
  gResetCycled = 0;
  gResetLeft = 0;
  gResetProbing = 0;
  gResetProbeOk = 0;
  gResetT0 = millis();
  clearAtPending();
  if (!gModem.isReady() && !(gModem.isOff() && (gPhase == Phase::Idle || gPhase == Phase::Bench))) {
    return putReply(reply, "Err - lte busy");
  }
  if (gModem.isOff()) {
    gResetCycled = 1;
    gResetStep = 3;
    lastBegin("reset", "modem reset: power on");
  } else {
    gResetStep = 0;
    lastBegin("reset", "modem reset: CFUN=1,1");
  }
  if (!startBench(BenchKind::Reset)) {
    lastSetHead("modem reset: power on failed");
    return putReply(reply, "Err - power on");
  }
  return putReply(reply, "OK");
}

bool lteCheckinHandleCli(char* command, char* reply, bool remote, bool adminAuth) {
  if (!command || !reply) return false;
  AdminAuthGuard auth(adminAuth);
#if defined(LTE_OTA) && LTE_OTA
  if (lteOtaHandleCli(command, reply, remote, adminAuth)) return true;
#endif
  if (tlsSockActive() || gTlsPending) return putReply(reply, "Err - lte busy (tls)");
  if (strcmp(command, "lte") == 0 || strcmp(command, "lte help") == 0 || strcmp(command, "lte help 1") == 0) {
    return replyHelp(reply, remote, 1);
  }
  if (strcmp(command, "lte help 2") == 0) return replyHelp(reply, remote, 2);
  if (strcmp(command, "lte status") == 0) {
    if (!remote) printLteStatus();
    return replyStatus(reply);
  }
  if (strcmp(command, "lte crumb") == 0) {
    if (!remote) crumbPrintAll();
    char b[120];
    snprintf(b, sizeof(b), "crumb boot=%lu ph=%u step=%u at=%.15s prev=%s", (unsigned long)g_lte_crumb.boots,
             (unsigned)gPrevCrumb.phase, (unsigned)gPrevCrumb.step, gPrevCrumb.at, gHavePrevCrumb ? "yes" : "none");
    return putReply(reply, b);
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
    if (lteBatteryBlocksSession(gLastMv, gMinV)) return putReply(reply, "Err - low battery");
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
#endif
    if (gPhase == Phase::Idle && gBench == BenchKind::None && gGoal == Goal::None) {
#if defined(LTE_OTA) && LTE_OTA
      gOtaHold = false;
#endif
      return putReply(reply, "Err - nothing running");
    }
    gAborting = true;
    gAbortHoldUntil = (millis() + 300000UL) ? (millis() + 300000UL) : 1;
    clearAtPending();
    gForceCheckin = false;
    lastMarkAborted();
    Serial.println("lte: abort");
    if (modemNextAfterAbort() == MODEM_NEXT_STAY) endSessionStay();
    if (gModem.isOff()) {
      schedulePowerRetry();
      gModem.startPowerOn();
    }
    return putReply(reply, "OK - aborting");
  }
  if (strcmp(command, "lte off") == 0) {
    return putReply(reply, lteCliOffRemovedReply());
  }
  if (strcmp(command, "lte modem reset") == 0) {
    if (gWorkerCli || (remote && !gAdminAuth)) return putReply(reply, "Err - not allowed remotely");
#if defined(LTE_OTA) && LTE_OTA
    if (lteOtaBusy()) return putReply(reply, "Err - ota busy");
#endif
    if (lteBusy() && !atIdle()) return putReply(reply, "Err - lte busy");
    return startModemReset(reply);
  }
  if (strncmp(command, "lte timeout", 11) == 0 && (command[11] == 0 || command[11] == ' ')) {
    const char* v = (command[11] == ' ') ? command + 12 : "";
    long s = 0;
    if (!cliParseLong(v, 1, 180, &s)) return putReply(reply, "Err - 1..180");
    gAtTimeoutMs = (uint32_t)s * 1000UL;
    noteLteSettingChanged();
    return putReply(reply, "OK");
  }
  if (strncmp(command, "lte idle", 8) == 0 && (command[8] == 0 || command[8] == ' ')) {
    const char* v = (command[8] == ' ') ? command + 9 : "";
    long s = 0;
    if (!cliParseLong(v, 10, 600, &s)) return putReply(reply, "Err - 10..600");
    gAtIdleMs = (uint32_t)s * 1000UL;
    noteLteSettingChanged();
    return putReply(reply, "OK");
  }
  if (strncmp(command, "lte simdet", 10) == 0 && (command[10] == 0 || command[10] == ' ')) {
    if (gWorkerCli || (remote && !gAdminAuth)) return putReply(reply, "Err - not allowed remotely");
    const char* v = (command[10] == ' ') ? command + 11 : "";
    while (*v == ' ') v++;
    if (*v == 0) return putReply(reply, simDetName(gSimDet));
    SimDetMode mode = SIMDET_AUTO;
    if (!simDetParse(v, &mode)) return putReply(reply, "Err - auto|on|off");
    gSimDet = mode;
    if (!saveCfg()) return putReply(reply, "Err - prefs");
    noteLteSettingChanged();
    return putReply(reply, "OK");
  }
  {
    AtUser u;
    int sec = -1;
    AtCliKind kind = atParseCli(command, &sec, &u);
    if (kind != AT_CLI_NONE) {
      if (kind == AT_CLI_BANG && (sec < 1 || sec > 180)) return putReply(reply, "Err - lte at! <sec> <cmd>");
      if (!u.ok) {
        if (u.tooLong) return putReply(reply, "Err - AT too long");
        return putReply(reply, kind == AT_CLI_BANG ? "Err - lte at! <sec> <cmd>" : "Err - empty AT");
      }
      if (!exactAllowed(remote) && atAsksPosition(u.text))
        return putReply(reply, "Err - position is serial/LTE only");
      if (lteBusy() && !atIdle()) return putReply(reply, "Err - lte busy");
      uint32_t ms = (kind == AT_CLI_BANG) ? (uint32_t)sec * 1000UL : gAtTimeoutMs;
      return queueAtCmd(u.text, ms, reply);
    }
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
    if (!sessionWanted()) return putReply(reply, "Err - not configured");
    // Idempotent while an enroll or check-in is already in progress.
    if (lteBusy()) {
      if (strcmp(busyWord(), "checkin") == 0) return putReply(reply, "Err - lte busy (check-in running)");
      if (strcmp(busyWord(), "push") == 0) {
        gPushYield = 1;
        gForceCheckin = true;
        gUserCheckin = true;
        lastBegin("checkin", "checkin: running");
        return putReply(reply, "OK");
      }
      if (lteCheckinStopsGps(strcmp(busyWord(), "gps") == 0, gGpsAuto)) {
        // GNSS and LTE data cannot run together on the BG77. Stop the automatic
        // search; the check-in runs next and the GPS rerun is rescheduled.
        gGpsCutShort = true;
        gForceCheckin = true;
        gUserCheckin = true;
        lastBegin("checkin", "checkin: running (gps stopped)");
        return putReply(reply, "OK - stopping auto GPS, check-in next");
      }
      return putReply(reply, "Err - lte busy");
    }
    gForceCheckin = true;
    gUserCheckin = true;
    lastBegin("checkin", "checkin: running");
    if (gPhase == Phase::Idle) gNextDue = millis();
    return putReply(reply, "OK");
  }
  if (strcmp(command, "lte unenroll") == 0) {
    if (remote && !adminAuth) return putReply(reply, "Err - not allowed remotely");
    gUserCheckin = false;
    gFailCount = 0;
    gBackoffMs = 0;
    bool saved = clearPortalCreds();
    gNextDue = millis() + gInterval * 1000UL;
    lastBegin("unenrolled", "unenrolled");
    stopLteSession();
    if (!saved) return putReply(reply, "Err - prefs");
    return putReply(reply, "OK - unenrolled; set lte.enroll <key> to enroll again");
  }
  if (strcmp(command, "get lte") == 0) {
    char line[160];
    snprintf(line, sizeof(line), "m=%s i=%lu v=%u id=%s modem=%s",
             modeName(), (unsigned long)gInterval, (unsigned)gMinV, gId, modemName());
    return putReply(reply, line);
  }
  if (strncmp(command, "get lte.", 8) == 0) {
    const char* k = command + 8;
    if (strcmp(k, "url") == 0) return putReply(reply, gUrl);
    if (strcmp(k, "id") == 0) return putReply(reply, gId);
    if (strcmp(k, "token") == 0) return replyToken(reply);
    if (strcmp(k, "enroll") == 0) return putReply(reply, gEnroll[0] ? "set" : "(none)");
    if (strcmp(k, "loc") == 0) return putReply(reply, lteLocName(gLocPol));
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
    if (strcmp(k, "mode") == 0) return putReply(reply, modeName());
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
    if (strcmp(k, "simdet") == 0) {
      if (gWorkerCli || (remote && !gAdminAuth)) return putReply(reply, "Err - not allowed remotely");
      return putReply(reply, simDetName(gSimDet));
    }
    if (strcmp(k, "udp") == 0) {
      return putReply(reply, gUdpOn ? "on" : "off");
    }
    if (strcmp(k, "push") == 0) {
      if (gWorkerCli || (remote && !gAdminAuth)) return putReply(reply, "Err - not allowed remotely");
      return putReply(reply, gPushOn ? "on" : "off");
    }
    if (strcmp(k, "push.port") == 0) {
      if (gWorkerCli || (remote && !gAdminAuth)) return putReply(reply, "Err - not allowed remotely");
      char b[8];
      snprintf(b, sizeof(b), "%u", (unsigned)gPushPort);
      return putReply(reply, b);
    }
    return putReply(reply, "Err - unknown lte key");
  }
  if (strcmp(command, "lte") == 0 || strncmp(command, "lte ", 4) == 0) {
    return putReply(reply, "Err - unknown, try: lte help");
  }
  if (strncmp(command, "set lte.", 8) != 0) return false;
  const char* rest = command + 8;
  bool ok = false;
  bool kickEnroll = false;
  if (strncmp(rest, "url", 3) == 0 && (rest[3] == 0 || rest[3] == ' ')) {
    return putReply(reply, lteCliUrlFixedReply());
  } else if (strncmp(rest, "id ", 3) == 0) {
    if (gWorkerCli) return putReply(reply, "Err - not allowed remotely");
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
    if (gWorkerCli) return putReply(reply, "Err - not allowed remotely");
    if (n < 1 || n > 80) return putReply(reply, "Err - bad token");
    for (size_t i = 0; i < n; i++) {
      if (tmp[i] == ' ' || tmp[i] == '"' || tmp[i] == '\r') return putReply(reply, "Err - bad token");
    }
    copyClip(gToken, sizeof(gToken), tmp);
    gLoggedToken = false;
    gLoggedCfg = false;
    ok = true;
  } else if (strncmp(rest, "enroll", 6) == 0 && (rest[6] == 0 || rest[6] == ' ')) {
    if (remote && !adminAuth) return putReply(reply, "Err - not allowed remotely");
    const char* v = (rest[6] == ' ') ? rest + 7 : "";
    char tmp[68];
    trimCopy(tmp, sizeof(tmp), v);
    if (lteEnrollClearValue(tmp)) {
      gEnroll[0] = 0;
    } else if (!lteEnrollKeyOk(tmp)) {
      return putReply(reply, "Err - bad enroll key");
    } else {
      copyClip(gEnroll, sizeof(gEnroll), tmp);
      // A new key always wins: drop a stale id and token (e.g. after a
      // no-erase reflash) so enrollPending() is true.
      copyClip(gId, sizeof(gId), LTE_DEFAULT_ID);
      copyClip(gToken, sizeof(gToken), LTE_DEFAULT_TOKEN);
      gLoggedToken = false;
      kickEnroll = true;
    }
    gLoggedCfg = false;
    ok = true;
  } else if (strncmp(rest, "loc", 3) == 0 && (rest[3] == 0 || rest[3] == ' ')) {
    if (remote && !adminAuth) return putReply(reply, "Err - not allowed remotely");
    const char* v = (rest[3] == ' ') ? rest + 4 : "";
    char tmp[16];
    trimCopy(tmp, sizeof(tmp), v);
    LteLocPolicy pol;
    if (!lteLocParse(tmp, &pol)) return putReply(reply, "Err - hidden|coarse|precise");
    gLocPol = pol;
    ok = true;
  } else if (strncmp(rest, "apn", 3) == 0 && (rest[3] == 0 || rest[3] == ' ')) {
    const char* v = (rest[3] == ' ') ? rest + 4 : "";
    char tmp[64];
    trimCopy(tmp, sizeof(tmp), v);
    if (strchr(tmp, '"')) return putReply(reply, "Err - bad apn");
    copyClip(gApn, sizeof(gApn), lteResolveApnPreset(tmp));
    ok = true;
  } else if (strncmp(rest, "interval ", 9) == 0) {
    long sec = 0;
    if (!cliParseLong(rest + 9, kMinInterval, kMaxInterval, &sec))
      return putReply(reply, "Err - 60..604800");
    gInterval = (uint32_t)sec;
    ok = true;
  } else if (strncmp(rest, "minv ", 5) == 0) {
    long mv = 0;
    if (!cliParseLong(rest + 5, 3000, 4300, &mv)) return putReply(reply, "Err - 3000..4300");
    gMinV = (uint16_t)mv;
    ok = true;
  } else if (strncmp(rest, "mode ", 5) == 0) {
    if (gWorkerCli) return putReply(reply, "Err - not allowed remotely");
    char tmp[16];
    trimCopy(tmp, sizeof(tmp), rest + 5);
    if (strcmp(tmp, "off") == 0) gMode = Mode::Off;
    else if (strcmp(tmp, "periodic") == 0) gMode = Mode::Periodic;
    else return putReply(reply, "Err - off|periodic");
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
    noteLteSettingChanged();
    return putReply(reply, "OK");
  } else if (strncmp(rest, "simdet", 6) == 0 && (rest[6] == 0 || rest[6] == ' ')) {
    if (gWorkerCli || (remote && !gAdminAuth)) return putReply(reply, "Err - not allowed remotely");
    const char* v = (rest[6] == ' ') ? rest + 7 : "";
    char tmp[8];
    trimCopy(tmp, sizeof(tmp), v);
    SimDetMode mode = SIMDET_AUTO;
    if (!simDetParse(tmp, &mode)) return putReply(reply, "Err - auto|on|off");
    gSimDet = mode;
    ok = true;
  } else if (strncmp(rest, "timeout", 7) == 0 && (rest[7] == 0 || rest[7] == ' ')) {
    const char* v = (rest[7] == ' ') ? rest + 8 : "";
    long s = 0;
    if (!cliParseLong(v, 1, 180, &s)) return putReply(reply, "Err - 1..180");
    gAtTimeoutMs = (uint32_t)s * 1000UL;
    noteLteSettingChanged();
    return putReply(reply, "OK");
  } else if (strncmp(rest, "idle", 4) == 0 && (rest[4] == 0 || rest[4] == ' ')) {
    const char* v = (rest[4] == ' ') ? rest + 5 : "";
    long s = 0;
    if (!cliParseLong(v, 10, 600, &s)) return putReply(reply, "Err - 10..600");
    gAtIdleMs = (uint32_t)s * 1000UL;
    noteLteSettingChanged();
    return putReply(reply, "OK");
  } else if (strncmp(rest, "gps.interval ", 13) == 0) {
    long h = 0;
    if (!cliParseLong(rest + 13, 0, 168, &h)) return putReply(reply, "Err - 0..168");
    gGpsIntHours = (uint32_t)h;
    if (gGpsOn && gGpsIntHours == 0) {
      // keep any pending boot run; no periodic after that
    } else if (gGpsOn && gGpsNextMs == 0 && gGpsIntHours > 0) {
      gGpsSchedKind = GpsRunKind::Periodic;
      gGpsNextMs = millis() + gpsIntervalMs(gGpsIntHours);
    }
    ok = true;
  } else if (strncmp(rest, "gps.move ", 9) == 0) {
    long m = 0;
    if (!cliParseLong(rest + 9, 10, 20000, &m)) return putReply(reply, "Err - 10..20000");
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
  } else if (strncmp(rest, "push.port", 9) == 0 && (rest[9] == 0 || rest[9] == ' ')) {
    if (gWorkerCli || (remote && !gAdminAuth)) return putReply(reply, "Err - not allowed remotely");
    const char* v = (rest[9] == ' ') ? rest + 10 : "";
    long port = 0;
    if (!cliParseLong(v, PUSH_PORT_MIN, PUSH_PORT_MAX, &port))
      return putReply(reply, "Err - 1024..65535");
    if ((uint16_t)port != gPushPort) {
      gPushPort = (uint16_t)port;
      gPushUp = 0;
      gPushCloseFirst = 1;
      gPushRetry = 0;
    }
    ok = true;
  } else if (strncmp(rest, "udp", 3) == 0 && (rest[3] == 0 || rest[3] == ' ')) {
    const char* v = (rest[3] == ' ') ? rest + 4 : "";
    int on = 0;
    if (!cliParseOnOff(v, &on)) return putReply(reply, "Err - on|off");
    gUdpOn = (uint8_t)on;
    ok = true;
  } else if (strncmp(rest, "push", 4) == 0 && (rest[4] == 0 || rest[4] == ' ')) {
    if (gWorkerCli || (remote && !gAdminAuth)) return putReply(reply, "Err - not allowed remotely");
    const char* v = (rest[4] == ' ') ? rest + 5 : "";
    int on = 0;
    if (!cliParseOnOff(v, &on)) return putReply(reply, "Err - on|off");
    if ((uint8_t)on != gPushOn) {
      gPushOn = (uint8_t)on;
      if (!gPushOn) {
        if (gPushUp) gPushCloseFirst = 1;
        gPushUp = 0;
      }
      gPushRetry = 0;
    }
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
  } else {
    return putReply(reply, "Err - unknown lte key");
  }
  if (ok && !saveCfg()) return putReply(reply, "Err - prefs");
  if (ok) noteLteSettingChanged();
  // A valid key in periodic mode with a usable URL checks in now. A clear, a
  // bad key, mode off, or an unusable URL does not schedule one.
  if (kickEnroll && gMode == Mode::Periodic && urlUsable()) {
    gFailCount = 0;
    gBackoffMs = 0;
    gForceCheckin = true;
    gNextDue = millis();
  }
  return putReply(reply, "OK");
}

#if defined(LTE_OTA) && LTE_OTA
BG77Modem& lteBridgeModem() { return gModem; }
const char* lteBridgeApn() { return effApn(); }
void lteBridgeNoteNetApn(const char* resp) { lteParseContRdpApn(resp, gNetApn, sizeof(gNetApn)); }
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
    clearAtPending();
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
  if (gPhase == Phase::Idle && gBench == BenchKind::None && gGoal == Goal::None) return;
  endSessionStay();
}
void lteBridgeHoldModem(uint32_t ms) {
  gOtaHold = true;
  gOtaHoldUntil = millis() + ms;
}
void lteBridgeClearHold() { gOtaHold = false; }
bool lteBridgeReply(char* reply, const char* s) { return putReply(reply, s); }

#if defined(LTE_OTA) && LTE_OTA
// Delta/full record for the last LTE OTA (OtaFlashWay.h). Load reads and deletes it, so it is
// only ever applied to the boot right after the flash that wrote it.
static const char kOtaWayPath[] = "/lte.otaway";
bool lteBridgeOtaWaySave(const char* text) {
  if (!gFs || !text || !text[0]) return false;
  gFs->remove(kOtaWayPath);
  File f = gFs->open(kOtaWayPath, FILE_O_WRITE);
  if (!f) return false;
  size_t n = strlen(text);
  size_t w = f.write((const uint8_t*)text, n);
  f.close();
  return w == n;
}
bool lteBridgeOtaWayLoad(char* out, size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = 0;
  if (!gFs || !gFs->exists(kOtaWayPath)) return false;
  File f = gFs->open(kOtaWayPath, FILE_O_READ);
  if (!f) {
    gFs->remove(kOtaWayPath);
    return false;
  }
  size_t n = 0;
  while (f.available() && n + 1 < cap) out[n++] = (char)f.read();
  f.close();
  out[n] = 0;
  gFs->remove(kOtaWayPath);
  return n > 0;
}
#endif
char* lteBridgeUrlBuf() { return gActiveUrl; }
size_t lteBridgeUrlCap() { return sizeof(gActiveUrl); }
uint32_t lteBridgeClockNow() { return gClockGet ? gClockGet() : 0; }
// True when the last check-in was good and just ended, so its data context is the one to use.
bool lteBridgeCtxFresh() {
  return lteOtaCtxFresh(gHaveCheckin && gFailCount == 0, gLastOkMs, millis());
}
// A failed update recorded its result for the "ota" field. Report it with one short check-in
// instead of waiting for the next scheduled one. At most one per 10 minutes, never a loop.
void lteBridgeNoteOtaFailed() {
  uint32_t now = millis();
  if (!lteOtaFollowAllowed(gOtaFollowHave, gOtaFollowAt, now)) return;
  if (!sessionWanted()) return;
  gOtaFollowHave = true;
  gOtaFollowAt = now;
  gNextDue = lteOtaFollowDue(gNextDue, now);
  Serial.println("lte: check-in soon to report the failed update");
}
uint8_t* lteBridgeCap() { return gCap; }
size_t lteBridgeCapCap() { return sizeof(gCap); }
#endif

#endif
