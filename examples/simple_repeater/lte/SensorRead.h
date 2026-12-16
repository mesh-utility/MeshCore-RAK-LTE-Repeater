#pragma once

// Text form of the environmental readings for the read-only CLI command
// "sensors read". Pure C++11. No Arduino, no CayenneLPP object, no printf
// floats. Host-tested by tools/rak-lte/test_sensorread.cpp.
//
// The firmware runs sensors.querySensors(TELEM_PERM_ENVIRONMENT, lpp), the
// same call the mesh telemetry request uses, then hands the LPP bytes here.
// GPS is never asked for (no TELEM_PERM_LOCATION) and any GPS field in the
// bytes is skipped as well, so no position can reach the reply.
//
// Reply: space-separated name=value pairs, lowercase names, numeric values.
//   temperature=21.40 humidity=45.0 pressure=1013.2 altitude=32.0 mcu_temperature=31.25
// A measurement type reported by more than one reading gets the sensor name
// as a prefix (bme280.temperature=21.40 ina219.voltage=13.52). The same
// prefix and name twice gets a 2, 3, ... suffix (ina3221.voltage2).
// INA voltage + current on one channel: power is voltage * current to 3
// decimals, because LPP power is whole watts only.
// Nothing readable: "sensors: none".
// If the text does not fit, whole readings are kept and the rest dropped.
// The reply is never cut inside a name or a number.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Returns the sensor name for an LPP channel, or null. Lowercased and made
// [a-z0-9_] by the formatter.
typedef const char* (*SensorNameFn)(void* ctx, uint8_t channel);

struct SensorReadDef {
  uint8_t type;
  uint8_t size;   // data bytes after channel and type
  uint8_t sgn;    // 1 signed
  uint16_t mult;  // LPP multiplier
  uint8_t dec;    // decimals printed
  const char* name;  // null: known size, never printed
};

static const SensorReadDef kSensorReadDefs[] = {
    {0, 1, 0, 1, 0, nullptr},          // digital input
    {1, 1, 0, 1, 0, nullptr},          // digital output
    {2, 2, 1, 100, 2, "analog"},       // analog input
    {3, 2, 1, 100, 2, nullptr},        // analog output
    {100, 4, 0, 1, 0, "generic"},
    {101, 2, 0, 1, 0, "luminosity"},
    {102, 1, 0, 1, 0, nullptr},        // presence
    {103, 2, 1, 10, 2, "temperature"},
    {104, 1, 0, 2, 1, "humidity"},     // 0.5 %
    {113, 6, 0, 1, 0, nullptr},        // accelerometer
    {115, 2, 0, 10, 1, "pressure"},    // hPa
    {116, 2, 0, 100, 2, "voltage"},
    {117, 2, 0, 1000, 3, "current"},
    {118, 4, 0, 1, 0, "frequency"},
    {120, 1, 0, 1, 0, "percentage"},
    {121, 2, 1, 1, 1, "altitude"},
    {125, 2, 0, 1, 0, "concentration"},
    {128, 2, 0, 1, 0, "power"},
    {130, 4, 0, 1000, 3, "distance"},
    {131, 4, 0, 1000, 3, "energy"},
    {132, 2, 0, 1, 0, "direction"},
    {133, 4, 0, 1, 0, nullptr},        // unix time
    {134, 6, 0, 1, 0, nullptr},        // gyrometer
    {135, 3, 0, 1, 0, nullptr},        // colour
    {136, 9, 0, 1, 0, nullptr},        // GPS: never printed
    {142, 1, 0, 1, 0, nullptr},        // switch
};

constexpr uint8_t kSensorReadTypeVoltage = 116;
constexpr uint8_t kSensorReadTypeCurrent = 117;
constexpr uint8_t kSensorReadTypePower = 128;
constexpr int kSensorReadMax = 64;  // 180 LPP bytes / 3 bytes smallest field = 60

struct SensorReadVal {
  uint8_t ch;
  uint8_t def;      // index into kSensorReadDefs
  int64_t raw;      // signed value in LPP units
};

inline const SensorReadDef* sensorReadFind(uint8_t type, uint8_t* idx) {
  for (size_t i = 0; i < sizeof(kSensorReadDefs) / sizeof(kSensorReadDefs[0]); i++) {
    if (kSensorReadDefs[i].type == type) {
      *idx = (uint8_t)i;
      return &kSensorReadDefs[i];
    }
  }
  return nullptr;
}

// Decodes printable fields. Stops at an unknown type or a field cut short.
inline int sensorReadDecode(const uint8_t* lpp, size_t len, SensorReadVal* out, int maxOut) {
  int n = 0;
  size_t i = 0;
  while (lpp && i + 2 <= len && n < maxOut) {
    uint8_t idx = 0;
    const SensorReadDef* d = sensorReadFind(lpp[i + 1], &idx);
    if (!d) break;
    if (i + 2 + d->size > len) break;
    if (d->name) {
      uint32_t u = 0;
      for (uint8_t k = 0; k < d->size; k++) u = (u << 8) | lpp[i + 2 + k];
      int64_t v = (int64_t)u;
      if (d->sgn) {
        uint32_t signBit = 1u << (d->size * 8 - 1);
        if (u & signBit) v = (int64_t)u - ((int64_t)signBit << 1);
      }
      out[n].ch = lpp[i];
      out[n].def = idx;
      out[n].raw = v;
      n++;
    }
    i += 2 + d->size;
  }
  return n;
}

// value = num / den, printed with dec decimals (rounded half away from zero).
inline size_t sensorReadFixed(char* dst, size_t cap, int64_t num, int64_t den, uint8_t dec) {
  if (cap < 2 || den <= 0) return 0;
  bool neg = num < 0;
  uint64_t a = neg ? (uint64_t)(-num) : (uint64_t)num;
  uint64_t scale = 1;
  for (uint8_t i = 0; i < dec; i++) scale *= 10;
  uint64_t q = (a * scale * 2 + (uint64_t)den) / ((uint64_t)den * 2);
  uint64_t ip = q / scale;
  uint64_t fp = q % scale;
  if (q == 0) neg = false;
  char tmp[32];
  size_t t = 0;
  uint64_t x = ip;
  do {
    tmp[t++] = (char)('0' + (x % 10));
    x /= 10;
  } while (x && t < sizeof(tmp));
  size_t w = 0;
  if (neg) {
    if (w + 1 >= cap) return 0;
    dst[w++] = '-';
  }
  if (w + t >= cap) return 0;
  while (t) dst[w++] = tmp[--t];
  if (dec) {
    if (w + 1 + dec >= cap) return 0;
    dst[w++] = '.';
    for (int i = (int)dec - 1; i >= 0; i--) {
      uint64_t p = 1;
      for (int k = 0; k < i; k++) p *= 10;
      dst[w++] = (char)('0' + ((fp / p) % 10));
    }
  }
  dst[w] = 0;
  return w;
}

inline size_t sensorReadClean(char* dst, size_t cap, const char* src) {
  size_t w = 0;
  for (; src && *src && w + 1 < cap && w < 16; src++) {
    char c = *src;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) c = '_';
    dst[w++] = c;
  }
  dst[w] = 0;
  return w;
}

inline bool sensorReadAppend(char* out, size_t cap, size_t* w, const char* entry) {
  size_t el = strlen(entry);
  size_t need = el + (*w ? 1 : 0);
  if (*w + need + 1 > cap) return false;
  if (*w) out[(*w)++] = ' ';
  memcpy(out + *w, entry, el);
  *w += el;
  out[*w] = 0;
  return true;
}

// lpp/len: bytes from sensors.querySensors. mcuTemp: pass haveMcu=false when
// the board has none or it is NaN. Returns the text length.
inline size_t sensorReadFormat(const uint8_t* lpp, size_t len, SensorNameFn nameFn, void* ctx, bool haveMcu,
                               float mcuTemp, char* out, size_t cap) {
  if (!out || cap < 16) return 0;
  out[0] = 0;
  SensorReadVal v[kSensorReadMax];
  int n = sensorReadDecode(lpp, len, v, kSensorReadMax);
  size_t w = 0;
  bool any = false;
  for (int i = 0; i < n; i++) {
    const SensorReadDef* di = &kSensorReadDefs[v[i].def];
    // Prefix when another reading shares the measurement name.
    bool dupBase = false;
    for (int j = 0; j < n; j++)
      if (j != i && strcmp(kSensorReadDefs[v[j].def].name, di->name) == 0) dupBase = true;
    char name[48];
    size_t nw = 0;
    if (dupBase) {
      char sn[20];
      const char* raw = nameFn ? nameFn(ctx, v[i].ch) : nullptr;
      if (raw && raw[0]) {
        sensorReadClean(sn, sizeof(sn), raw);
      } else {
        sn[0] = 'c';
        sn[1] = 'h';
        sn[2] = (char)('0' + (v[i].ch / 10) % 10);
        sn[3] = (char)('0' + v[i].ch % 10);
        sn[4] = 0;
      }
      nw = strlen(sn);
      memcpy(name, sn, nw);
      name[nw++] = '.';
    }
    size_t bl = strlen(di->name);
    memcpy(name + nw, di->name, bl);
    nw += bl;
    name[nw] = 0;
    // Same prefix and name earlier in the list: add 2, 3, ...
    int occ = 1;
    for (int j = 0; j < i; j++) {
      if (strcmp(kSensorReadDefs[v[j].def].name, di->name) != 0) continue;
      if (!dupBase) continue;
      const char* a = nameFn ? nameFn(ctx, v[j].ch) : nullptr;
      const char* b = nameFn ? nameFn(ctx, v[i].ch) : nullptr;
      char ca[20], cb[20];
      sensorReadClean(ca, sizeof(ca), a ? a : "");
      sensorReadClean(cb, sizeof(cb), b ? b : "");
      if (strcmp(ca, cb) == 0 && (ca[0] || v[j].ch == v[i].ch)) occ++;
    }
    if (occ > 1) {
      name[nw++] = (char)('0' + (occ > 9 ? 9 : occ));
      name[nw] = 0;
    }
    char num[32];
    size_t nl;
    if (di->type == kSensorReadTypePower) {
      // Voltage and current on this channel: V * A is finer than whole watts.
      int64_t vr = -1, cr = -1;
      for (int j = 0; j < n; j++) {
        if (v[j].ch != v[i].ch) continue;
        if (kSensorReadDefs[v[j].def].type == kSensorReadTypeVoltage) vr = v[j].raw;
        if (kSensorReadDefs[v[j].def].type == kSensorReadTypeCurrent) cr = v[j].raw;
      }
      if (vr >= 0 && cr >= 0) nl = sensorReadFixed(num, sizeof(num), vr * cr, 100000, 3);  // 0.01 V * 0.001 A = 1e-5 W
      else nl = sensorReadFixed(num, sizeof(num), v[i].raw, di->mult, di->dec);
    } else {
      nl = sensorReadFixed(num, sizeof(num), v[i].raw, di->mult, di->dec);
    }
    if (!nl) continue;
    char entry[96];
    size_t el = nw;
    memcpy(entry, name, nw);
    entry[el++] = '=';
    memcpy(entry + el, num, nl + 1);
    if (!sensorReadAppend(out, cap, &w, entry)) {
      any = true;  // readings exist; the rest did not fit
      return w ? w : 0;
    }
    any = true;
  }
  if (haveMcu && mcuTemp == mcuTemp && mcuTemp > -500.0f && mcuTemp < 500.0f) {
    int64_t c = (int64_t)(mcuTemp * 100.0f + (mcuTemp < 0 ? -0.5f : 0.5f));
    char num[32];
    size_t nl = sensorReadFixed(num, sizeof(num), c, 100, 2);
    if (nl) {
      char entry[64];
      memcpy(entry, "mcu_temperature=", 16);
      memcpy(entry + 16, num, nl + 1);
      if (sensorReadAppend(out, cap, &w, entry)) any = true;
    }
  }
  if (!any) {
    memcpy(out, "sensors: none", 14);
    return 13;
  }
  return w;
}
