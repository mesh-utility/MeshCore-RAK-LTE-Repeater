#include "LteTelem.h"

#include <cstdio>
#include <cstring>

static int gFail = 0;

static void pass(const char* name) { std::printf("PASS %s\n", name); }

static void fail(const char* name, const char* why) {
  std::printf("FAIL %s: %s\n", name, why);
  gFail = 1;
}

static int32_t sx24(const uint8_t* p) {
  uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
  if (v & 0x800000u) v |= 0xFF000000u;
  return (int32_t)v;
}

static int16_t be16(const uint8_t* p) {
  return (int16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

struct Rec {
  uint8_t ch;
  uint8_t type;
  uint8_t raw[12];
  uint8_t n;
};

static int parseLpp(const uint8_t* b, size_t len, Rec* out, int cap) {
  size_t i = 0;
  int k = 0;
  while (i + 2 <= len) {
    uint8_t ch = b[i++];
    uint8_t ty = b[i++];
    size_t sz = 0;
    if (ty == kLppDigitalInput) sz = 1;
    else if (ty == kLppAnalogInput) sz = 2;
    else if (ty == kLppGenericSensor) sz = 4;
    else if (ty == kLppGps) sz = 9;
    else return -1;
    if (i + sz > len) return -1;
    if (k < cap) {
      out[k].ch = ch;
      out[k].type = ty;
      out[k].n = (uint8_t)sz;
      std::memcpy(out[k].raw, b + i, sz);
    }
    i += sz;
    k++;
  }
  if (i != len) return -1;
  return k;
}

static const Rec* findCh(const Rec* r, int n, uint8_t ch) {
  for (int i = 0; i < n; i++) {
    if (r[i].ch == ch) return &r[i];
  }
  return nullptr;
}

static LteTelemSnapshot fullSnap() {
  LteTelemSnapshot s;
  std::memset(&s, 0, sizeof(s));
  s.csq = 10;  // -113 + 20 = -93 dBm
  s.modem = LTE_TELEM_MODEM_RUNNING;
  s.have_checkin = true;
  s.checkin_age_s = 3600;
  s.fails = 7;
  s.batt_low = true;
  s.gps_valid = true;
  s.gps_lat = 37.75;
  s.gps_lon = -122.25;
  s.gps_alt = 10.0f;
  return s;
}

static void expectChannels(const char* name, const uint8_t* buf, size_t n, bool rssi, bool age, bool gps) {
  Rec rec[8];
  int k = parseLpp(buf, n, rec, 8);
  if (k < 0) {
    fail(name, "lpp parse");
    return;
  }
  int want = 2 + (rssi ? 1 : 0) + (age ? 1 : 0) + (gps ? 1 : 0);
  if (k != want) {
    char b[64];
    std::snprintf(b, sizeof(b), "records %d want %d", k, want);
    fail(name, b);
    return;
  }
  bool ok = true;
  if ((findCh(rec, k, LTE_TELEM_CH_RSSI) != nullptr) != rssi) ok = false;
  if (findCh(rec, k, LTE_TELEM_CH_MODEM) == nullptr) ok = false;
  if ((findCh(rec, k, LTE_TELEM_CH_AGE) != nullptr) != age) ok = false;
  if (findCh(rec, k, LTE_TELEM_CH_FAILS) == nullptr) ok = false;
  if (findCh(rec, k, LTE_TELEM_CH_BATTLOW) != nullptr) ok = false;
  if ((findCh(rec, k, LTE_TELEM_CH_GPS) != nullptr) != gps) ok = false;
  if (ok) pass(name);
  else fail(name, "channel set");
}

int main() {
  if (lteTelemAllowed(true)) pass("allowed admin");
  else fail("allowed admin", "false");
  if (!lteTelemAllowed(false)) pass("allowed guest/read-only/read-write");
  else fail("allowed guest/read-only/read-write", "true");

  if (lteTelemRssiDbm(0) == -113 && lteTelemRssiDbm(31) == -51 && lteTelemRssiDbm(10) == -93)
    pass("rssi formula");
  else fail("rssi formula", "csq map");
  if (!lteTelemCsqKnown(99) && !lteTelemCsqKnown(-1) && !lteTelemCsqKnown(32) && lteTelemCsqKnown(0) &&
      lteTelemCsqKnown(31))
    pass("csq known 0..31");
  else fail("csq known 0..31", "range");

  if (lteTelemModemCode(true, false) == LTE_TELEM_MODEM_OFF &&
      lteTelemModemCode(false, false) == LTE_TELEM_MODEM_ON &&
      lteTelemModemCode(true, true) == LTE_TELEM_MODEM_RUNNING &&
      lteTelemModemCode(false, true) == LTE_TELEM_MODEM_RUNNING)
    pass("modem codes");
  else fail("modem codes", "map");

  if (!lteTelemSessionActive(nullptr) && !lteTelemSessionActive("") && !lteTelemSessionActive("-") &&
      !lteTelemSessionActive("hold") && lteTelemSessionActive("checkin") && lteTelemSessionActive("ota") &&
      lteTelemSessionActive("shutdown") && lteTelemSessionActive("test") && lteTelemSessionActive("gps") &&
      lteTelemSessionActive("at"))
    pass("session words");
  else fail("session words", "hold or idle counted");

  if (lteTelemRoom(167, 161, 180, 0) == 157) pass("room empty is 157");
  else fail("room empty is 157", "cap");
  if (lteTelemRoom(167, 161, 180, 8) == 149) pass("room after 8 byte sensors");
  else fail("room after 8 byte sensors", "cap");
  if (lteTelemRoom(167, 161, 180, 150) == 7) pass("room nearly full packet");
  else fail("room nearly full packet", "cap");
  if (lteTelemRoom(167, 161, 180, 160) == 0) pass("room over packet cap");
  else fail("room over packet cap", "nonzero");
  if (lteTelemRoom(167, 161, 10, 8) == 2) pass("room limited by lpp buffer");
  else fail("room limited by lpp buffer", "cap");

  LteTelemSnapshot snap = fullSnap();
  if (lteTelemBlockSize(&snap) == kLteTelemMaxBytes && kLteTelemMaxBytes == 27) pass("full block 27");
  else fail("full block 27", "size");

  uint8_t buf[64];
  std::memset(buf, 0xA5, sizeof(buf));
  size_t n = lteTelemEncode(false, &snap, buf, sizeof(buf));
  bool untouched = (n == 0);
  for (size_t i = 0; i < sizeof(buf); i++) {
    if (buf[i] != 0xA5) untouched = false;
  }
  if (untouched) pass("guest/read-only appends nothing");
  else fail("guest/read-only appends nothing", "wrote bytes");

  // Same gate: read-only and read-write are not isAdmin().
  n = lteTelemEncode(false, &snap, buf, 0);
  if (n == 0 && buf[0] == 0xA5) pass("read-only zero room still untouched");
  else fail("read-only zero room still untouched", "wrote");

  std::memset(buf, 0xA5, sizeof(buf));
  n = lteTelemEncode(true, &snap, buf, kLteTelemMaxBytes - 1);
  untouched = (n == 0);
  for (size_t i = 0; i < sizeof(buf); i++) {
    if (buf[i] != 0xA5) untouched = false;
  }
  if (untouched) pass("one byte short drops the block");
  else fail("one byte short drops the block", "partial write");

  std::memset(buf, 0xA5, sizeof(buf));
  uint8_t prefix[4] = {0x01, 0x74, 0x01, 0x90};
  std::memcpy(buf, prefix, 4);
  size_t room = lteTelemRoom(167, 161, 180, 4);
  n = lteTelemEncode(true, &snap, buf + 4, room);
  if (n == 27 && std::memcmp(buf, prefix, 4) == 0 && buf[4 + n] == 0xA5) pass("admin keeps prefix and fits");
  else fail("admin keeps prefix and fits", "layout");

  expectChannels("admin full channels", buf + 4, n, true, true, true);

  Rec rec[8];
  int k = parseLpp(buf + 4, n, rec, 8);
  if (k == 5) {
    const Rec* rssi = findCh(rec, k, LTE_TELEM_CH_RSSI);
    const Rec* modem = findCh(rec, k, LTE_TELEM_CH_MODEM);
    const Rec* age = findCh(rec, k, LTE_TELEM_CH_AGE);
    const Rec* fails = findCh(rec, k, LTE_TELEM_CH_FAILS);
    const Rec* batt = findCh(rec, k, LTE_TELEM_CH_BATTLOW);
    const Rec* gps = findCh(rec, k, LTE_TELEM_CH_GPS);
    bool values = rssi && rssi->type == kLppAnalogInput && be16(rssi->raw) == -9300;
    values = values && modem && modem->type == kLppDigitalInput && modem->raw[0] == LTE_TELEM_MODEM_RUNNING;
    values = values && age && age->type == kLppGenericSensor && be32(age->raw) == 3600;
    values = values && fails && fails->type == kLppDigitalInput && fails->raw[0] == 7;
    values = values && batt == nullptr;
    values = values && gps && gps->type == kLppGps;
    if (values) {
      double lat = sx24(gps->raw) / 10000.0;
      double lon = sx24(gps->raw + 3) / 10000.0;
      double alt = sx24(gps->raw + 6) / 100.0;
      if (lat == 37.75 && lon == -122.25 && alt == 10.0) pass("admin field values");
      else fail("admin field values", "gps quantize");
    } else {
      fail("admin field values", "decode");
    }
  } else {
    fail("admin field values", "record count");
  }

  // CSQ 0 -> -113.00 dBm, analog int16 -11300 = 0xD3DC.
  snap.csq = 0;
  std::memset(buf, 0, sizeof(buf));
  n = lteTelemEncode(true, &snap, buf, sizeof(buf));
  if (n >= 4 && buf[0] == LTE_TELEM_CH_RSSI && buf[1] == kLppAnalogInput && buf[2] == 0xD3 && buf[3] == 0xDC)
    pass("csq 0 rssi bytes");
  else fail("csq 0 rssi bytes", "not 0xD3DC");

  snap = fullSnap();
  snap.csq = 99;
  std::memset(buf, 0xA5, sizeof(buf));
  n = lteTelemEncode(true, &snap, buf, sizeof(buf));
  if (n == 23) expectChannels("csq 99 skips rssi", buf, n, false, true, true);
  else fail("csq 99 skips rssi", "size");

  snap.csq = 32;
  n = lteTelemEncode(true, &snap, buf, sizeof(buf));
  if (n == 23 && parseLpp(buf, n, rec, 8) > 0 && findCh(rec, parseLpp(buf, n, rec, 8), LTE_TELEM_CH_RSSI) == nullptr)
    pass("csq 32 skips rssi");
  else fail("csq 32 skips rssi", "present");

  snap = fullSnap();
  snap.have_checkin = false;
  snap.checkin_age_s = 999;
  n = lteTelemEncode(true, &snap, buf, sizeof(buf));
  if (n == 21) expectChannels("no check-in skips age", buf, n, true, false, true);
  else fail("no check-in skips age", "size");

  snap = fullSnap();
  snap.gps_valid = false;
  snap.gps_lat = 37.75;
  snap.gps_lon = -122.25;
  n = lteTelemEncode(true, &snap, buf, sizeof(buf));
  if (n == 16) expectChannels("invalid gps skipped", buf, n, true, true, false);
  else fail("invalid gps skipped", "size");

  snap = fullSnap();
  snap.csq = LTE_TELEM_CSQ_UNKNOWN;
  snap.have_checkin = false;
  snap.gps_valid = false;
  snap.modem = LTE_TELEM_MODEM_OFF;
  snap.fails = 0;
  snap.batt_low = false;
  n = lteTelemEncode(true, &snap, buf, sizeof(buf));
  if (n == 6) {
    expectChannels("minimum block", buf, n, false, false, false);
    k = parseLpp(buf, n, rec, 8);
    const Rec* modem = findCh(rec, k, LTE_TELEM_CH_MODEM);
    const Rec* fails = findCh(rec, k, LTE_TELEM_CH_FAILS);
    const Rec* batt = findCh(rec, k, LTE_TELEM_CH_BATTLOW);
    if (modem && modem->raw[0] == 0 && fails && fails->raw[0] == 0 && batt == nullptr)
      pass("minimum values off/0 no ch114");
    else fail("minimum values off/0 no ch114", "bytes");
  } else {
    fail("minimum block", "size");
  }

  // 5 bytes of packet room cannot hold the 6-byte minimum. Prefix stays.
  std::memset(buf, 0xA5, sizeof(buf));
  std::memcpy(buf, prefix, 4);
  room = lteTelemRoom(167, 161, 180, 152);  // 5
  n = lteTelemEncode(true, &snap, buf + 4, room);
  untouched = (n == 0 && room == 5);
  for (size_t i = 4; i < sizeof(buf); i++) {
    if (buf[i] != 0xA5) untouched = false;
  }
  if (untouched && std::memcmp(buf, prefix, 4) == 0) pass("tight packet drops lte keeps sensors");
  else fail("tight packet drops lte keeps sensors", "wrote");

  snap = fullSnap();
  snap.gps_alt = 0.f;
  n = lteTelemEncode(true, &snap, buf, sizeof(buf));
  k = parseLpp(buf, n, rec, 8);
  const Rec* gps = (k > 0) ? findCh(rec, k, LTE_TELEM_CH_GPS) : nullptr;
  if (gps && sx24(gps->raw + 6) == 0) pass("unknown alt is 0");
  else fail("unknown alt is 0", "alt");

  if (lteTelemEncode(true, nullptr, buf, sizeof(buf)) == 0) pass("null snap");
  else fail("null snap", "wrote");
  if (lteTelemEncode(true, &snap, nullptr, sizeof(buf)) == 0) pass("null dest");
  else fail("null dest", "wrote");

  int cache = LTE_TELEM_CSQ_UNKNOWN;
  if (!lteCsqApplyRaw(&cache, 99) && cache == 99) pass("csq 99 stays unknown");
  else fail("csq 99 stays unknown", "wrote");
  if (lteCsqApplyRaw(&cache, 16) && cache == 16 && lteTelemRssiDbm(cache) == -81)
    pass("csq 16 is -81 dBm");
  else fail("csq 16 is -81 dBm", "map");
  if (!lteCsqApplyRaw(&cache, 99) && cache == 16) pass("unknown does not wipe valid csq");
  else fail("unknown does not wipe valid csq", "wiped");
  if (!lteCsqApplyRaw(&cache, 32) && cache == 16) pass("csq 32 ignored");
  else fail("csq 32 ignored", "wrote");
  cache = LTE_TELEM_CSQ_UNKNOWN;
  if (lteCsqApplyRssi(&cache, 16) && cache == 16) pass("qcsq rssi 0..31 is csq");
  else fail("qcsq rssi 0..31 is csq", "map");
  cache = LTE_TELEM_CSQ_UNKNOWN;
  if (lteCsqApplyRssi(&cache, -81) && cache == 16 && lteTelemRssiDbm(cache) == -81)
    pass("qcsq rssi dBm maps to same csq");
  else fail("qcsq rssi dBm maps to same csq", "map");
  if (!lteCsqApplyRssi(&cache, 99) && cache == 16) pass("qcsq unknown keeps cache");
  else fail("qcsq unknown keeps cache", "wiped");
  if (!lteCsqApplyRaw(nullptr, 10) && !lteCsqApplyRssi(nullptr, -80)) pass("csq cache null");
  else fail("csq cache null", "wrote");

  snap = fullSnap();
  snap.csq = 16;
  n = lteTelemEncode(true, &snap, buf, sizeof(buf));
  k = parseLpp(buf, n, rec, 8);
  const Rec* ch110 = (k > 0) ? findCh(rec, k, LTE_TELEM_CH_RSSI) : nullptr;
  if (ch110 && be16(ch110->raw) == -8100 && findCh(rec, k, LTE_TELEM_CH_BATTLOW) == nullptr)
    pass("ch110 matches csq cache, ch114 absent");
  else fail("ch110 matches csq cache, ch114 absent", "bytes");

  if (gFail) {
    std::printf("FAIL test-ltetelem\n");
    return 1;
  }
  std::printf("PASS test-ltetelem\n");
  return 0;
}
