#pragma once

// Admin-only LTE block for REQ_TYPE_GET_TELEMETRY_DATA.
// Pure C++11. No Arduino, no modem, no CayenneLPP object. Host-tested
// by tools/rak-lte/test_ltetelem.cpp.
//
// Channels are fixed and high. EnvironmentSensorManager hands out
// channels from TELEM_CHANNEL_SELF+1 (2) and stops after 16 sensors,
// so those stay at or below 17. Channel 1 is the node itself (voltage,
// MCU temperature, and on GPS builds the coarse node fix). Nothing else
// in this tree uses 110..115. Channel 114 is no longer sent.
//
// A telemetry request must not wake the modem. The firmware fills
// LteTelemSnapshot from RAM and this header only encodes it.
// Guest, read-only, and read-write pass isAdmin=false and get zero bytes.
// The subscription push path does not call this.
//
// If the applicable block does not fit in `room`, nothing is written.
// Callers pass the room that is left in both the LPP buffer and the
// reply packet (see lteTelemRoom). Existing sensor bytes stay as they are.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Cayenne LPP 1.6.1 type codes. Sizes include the channel and type bytes.
constexpr uint8_t kLppDigitalInput = 0;    // 1 byte
constexpr uint8_t kLppAnalogInput = 2;     // int16, 0.01, signed
constexpr uint8_t kLppGenericSensor = 100; // uint32, 1, unsigned (via float)
constexpr uint8_t kLppGps = 136;           // int24 lat, int24 lon, int24 alt

constexpr uint8_t LTE_TELEM_CH_RSSI = 110;
constexpr uint8_t LTE_TELEM_CH_MODEM = 111;
constexpr uint8_t LTE_TELEM_CH_AGE = 112;
constexpr uint8_t LTE_TELEM_CH_FAILS = 113;
constexpr uint8_t LTE_TELEM_CH_BATTLOW = 114; // retired; encoder no longer writes this channel
constexpr uint8_t LTE_TELEM_CH_GPS = 115;

// Modem state on channel 111 (digital input, one byte).
// 0 Off, 1 On (idle), 2 Running are the old profile words. The encoder still
// writes whatever the snapshot holds, so those codes stay valid.
// Firmware no longer emits 1 or 2. It fills modemReportState() from ModemPolicy.h:
//   0 Off       only if a caller sets reportOff (the firmware passes 0)
//   3 Registered  CEREG 1 or 5 and the SIM is usable
//   4 Searching   booting, recovering, or not registered yet
//   5 No SIM
//   6 Error       PIN/PUK, registration denied, or a failed power-on retry
// A failed recover is 6, not 0, and the firmware retries power-on every 60 s.
constexpr uint8_t LTE_TELEM_MODEM_OFF = 0;
constexpr uint8_t LTE_TELEM_MODEM_ON = 1;
constexpr uint8_t LTE_TELEM_MODEM_RUNNING = 2;

// 3GPP CSQ 99 means unknown. Anything outside 0..31 is treated the same.
// RSSI dBm = -113 + 2*csq. Omitted from the block when unknown.
constexpr int LTE_TELEM_CSQ_UNKNOWN = 99;

// Worst case: RSSI 4 + modem 3 + age 6 + fails 3 + GPS 11. Channel 114 is not sent.
constexpr size_t kLteTelemMaxBytes = 4 + 3 + 6 + 3 + 11;

struct LteTelemSnapshot {
  int csq;                  // last valid CSQ; 99 until a 0..31 reading this boot
  uint8_t modem;            // firmware: 3 Registered, 4 Searching, 5 No SIM, 6 Error
  bool have_checkin;        // a check-in has succeeded since boot
  uint32_t checkin_age_s;   // seconds since that success (uint32 millis delta)
  uint8_t fails;            // consecutive check-in failures, saturates at 250
  bool batt_low;            // unused. Channel 114 is not encoded
  bool gps_valid;           // cached exact fix is valid
  double gps_lat;
  double gps_lon;
  float gps_alt;            // metres; 0 when this boot has not stored one
};

// True only for the ACL admin role. perm_mask is requester-controlled and
// must not be passed here.
inline bool lteTelemAllowed(bool isAdmin) { return isAdmin; }

inline bool lteTelemCsqKnown(int csq) { return csq >= 0 && csq <= 31; }

inline int lteTelemRssiDbm(int csq) { return -113 + 2 * csq; }

// Shared CSQ cache for `lte status` and telemetry ch110. A valid 0..31
// overwrites the cache. 99 / failed / out of range leave a previous valid
// value in place. QCSQ RSSI is 0..31 on this BG77, or a dBm in [-113,-51].
inline bool lteCsqApplyRaw(int* cache, int csq) {
  if (!cache) return false;
  if (!lteTelemCsqKnown(csq)) return false;
  *cache = csq;
  return true;
}

inline bool lteCsqApplyRssi(int* cache, int rssi) {
  if (!cache) return false;
  if (lteTelemCsqKnown(rssi)) {
    *cache = rssi;
    return true;
  }
  if (rssi >= -113 && rssi <= -51) {
    int csq = (rssi + 113) / 2;
    if (csq < 0) csq = 0;
    if (csq > 31) csq = 31;
    *cache = csq;
    return true;
  }
  return false;
}

// busyWord() values from LteCheckin. "-" and "hold" are not a running session.
inline bool lteTelemSessionActive(const char* busyWord) {
  if (busyWord == nullptr || busyWord[0] == 0) return false;
  if (busyWord[0] == '-' && busyWord[1] == 0) return false;
  const char* h = "hold";
  const char* p = busyWord;
  while (*h && *p && *h == *p) {
    h++;
    p++;
  }
  if (*h == 0 && *p == 0) return false;
  return true;
}

inline uint8_t lteTelemModemCode(bool modemOff, bool sessionActive) {
  if (sessionActive) return LTE_TELEM_MODEM_RUNNING;
  if (modemOff) return LTE_TELEM_MODEM_OFF;
  return LTE_TELEM_MODEM_ON;
}

// How many more LPP bytes fit in the reply.
// plainMax: Mesh::createDatagram plaintext cap (data_len + MAC + block-1
//   <= MAX_PACKET_PAYLOAD). On this tree that is 184 - 2 - 15 = 167.
// pathReturnExtraMax: Mesh::createPathReturn extra_len cap with an empty
//   return path (path_bytes + extra_len + 5 <= MAX_PACKET_PAYLOAD - 2 - 16).
//   Empty path => 161. Both caps include the 4-byte response tag.
// lppCap: CayenneLPP buffer size (MAX_PACKET_PAYLOAD - 4 = 180).
// usedLpp: bytes already encoded (voltage, sensors, MCU temperature).
// Returns 0 when the existing reply is already over the packet cap.
inline size_t lteTelemRoom(size_t plainMax, size_t pathReturnExtraMax, size_t lppCap,
                           size_t usedLpp) {
  const size_t tag = 4;
  size_t replyMax = plainMax;
  if (pathReturnExtraMax < replyMax) replyMax = pathReturnExtraMax;
  size_t usedReply = tag + usedLpp;
  size_t pktRoom = (usedReply >= replyMax) ? 0 : (replyMax - usedReply);
  size_t lppRoom = (usedLpp >= lppCap) ? 0 : (lppCap - usedLpp);
  return (pktRoom < lppRoom) ? pktRoom : lppRoom;
}

inline size_t lteTelemBlockSize(const LteTelemSnapshot* snap) {
  if (snap == nullptr) return 0;
  size_t n = 3 + 3;  // modem, failures. Channel 114 is not sent.
  if (lteTelemCsqKnown(snap->csq)) n += 4;
  if (snap->have_checkin) n += 6;
  if (snap->gps_valid) n += 11;
  return n;
}

inline uint8_t* lteTelemPutBe(uint8_t* p, uint32_t v, uint8_t n) {
  for (uint8_t i = 0; i < n; i++) {
    p[n - 1 - i] = (uint8_t)(v & 0xFF);
    v >>= 8;
  }
  return p + n;
}

// Matches CayenneLPP::addField for a signed type (analog input, size 2).
inline uint32_t lteTelemEncodeSigned(float value, uint32_t mult, uint8_t size) {
  bool neg = value < 0;
  if (neg) value = -value;
  uint32_t v = (uint32_t)(value * (float)mult);
  if (neg) {
    uint32_t mask = (size >= 4) ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u);
    v &= mask;
    v = (mask - v + 1u) & mask;
  }
  return v;
}

inline uint8_t* lteTelemPutDigital(uint8_t* p, uint8_t channel, uint8_t value) {
  *p++ = channel;
  *p++ = kLppDigitalInput;
  *p++ = value;
  return p;
}

inline uint8_t* lteTelemPutAnalog(uint8_t* p, uint8_t channel, float value) {
  *p++ = channel;
  *p++ = kLppAnalogInput;
  return lteTelemPutBe(p, lteTelemEncodeSigned(value, 100u, 2), 2);
}

// Generic sensor is unsigned. Cayenne stores (uint32_t)(float * 1).
// Whole seconds are exact in float32 through 2^24.
inline uint8_t* lteTelemPutGeneric(uint8_t* p, uint8_t channel, float value) {
  if (value < 0) value = 0;
  uint32_t v = (uint32_t)value;
  *p++ = channel;
  *p++ = kLppGenericSensor;
  return lteTelemPutBe(p, v, 4);
}

// Matches CayenneLPP::addGPS: float degrees * 10000, alt metres * 100,
// each written as 24-bit two's complement. Altitude outside ±80000 m,
// or a NaN, is written as 0 (unknown).
inline uint8_t* lteTelemPutGps(uint8_t* p, uint8_t channel, double lat, double lon, float alt) {
  float latf = (float)lat;
  float lonf = (float)lon;
  if (!(alt == alt) || alt > 80000.f || alt < -80000.f) alt = 0.f;
  int32_t lati = (int32_t)(latf * 10000.0f);
  int32_t loni = (int32_t)(lonf * 10000.0f);
  int32_t alti = (int32_t)(alt * 100.0f);
  *p++ = channel;
  *p++ = kLppGps;
  p = lteTelemPutBe(p, (uint32_t)lati, 3);
  p = lteTelemPutBe(p, (uint32_t)loni, 3);
  p = lteTelemPutBe(p, (uint32_t)alti, 3);
  return p;
}

// Writes the LTE block. Returns 0 and does not write when the caller is
// not admin, snap/dst is null, or the whole block does not fit in room
// (and, internally, in kLteTelemMaxBytes). Optional fields are omitted
// before the fit check: unknown CSQ, no successful check-in, invalid GPS.
inline size_t lteTelemEncode(bool isAdmin, const LteTelemSnapshot* snap, uint8_t* dst, size_t room) {
  if (!lteTelemAllowed(isAdmin) || snap == nullptr) return 0;
  size_t need = lteTelemBlockSize(snap);
  if (need == 0 || need > kLteTelemMaxBytes || need > room || dst == nullptr) return 0;
  uint8_t tmp[kLteTelemMaxBytes];
  uint8_t* p = tmp;
  if (lteTelemCsqKnown(snap->csq)) p = lteTelemPutAnalog(p, LTE_TELEM_CH_RSSI, (float)lteTelemRssiDbm(snap->csq));
  p = lteTelemPutDigital(p, LTE_TELEM_CH_MODEM, snap->modem);
  if (snap->have_checkin) p = lteTelemPutGeneric(p, LTE_TELEM_CH_AGE, (float)snap->checkin_age_s);
  p = lteTelemPutDigital(p, LTE_TELEM_CH_FAILS, snap->fails);
  if (snap->gps_valid) p = lteTelemPutGps(p, LTE_TELEM_CH_GPS, snap->gps_lat, snap->gps_lon, snap->gps_alt);
  size_t n = (size_t)(p - tmp);
  if (n != need) return 0;
  memcpy(dst, tmp, n);
  return n;
}
