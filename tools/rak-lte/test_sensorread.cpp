// Host checks for the "sensors read" text formatter (SensorRead.h).

#include "SensorRead.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

static int gFail = 0;

static void expect(const char* name, bool ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) gFail++;
}

static void expectStr(const char* name, const std::string& got, const char* want) {
  bool ok = got == want;
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) {
    printf("  got : %s\n  want: %s\n", got.c_str(), want);
    gFail++;
  }
}

typedef std::vector<uint8_t> Lpp;

static void be(Lpp& l, uint32_t v, int n) {
  for (int i = n - 1; i >= 0; i--) l.push_back((uint8_t)(v >> (8 * i)));
}
static void temp(Lpp& l, uint8_t ch, float t) { l.push_back(ch); l.push_back(103); be(l, (uint16_t)(int16_t)lroundf(t * 10), 2); }
static void hum(Lpp& l, uint8_t ch, float h) { l.push_back(ch); l.push_back(104); be(l, (uint32_t)lroundf(h * 2), 1); }
static void pres(Lpp& l, uint8_t ch, float p) { l.push_back(ch); l.push_back(115); be(l, (uint32_t)lroundf(p * 10), 2); }
static void alt(Lpp& l, uint8_t ch, float a) { l.push_back(ch); l.push_back(121); be(l, (uint16_t)(int16_t)lroundf(a), 2); }
static void volt(Lpp& l, uint8_t ch, float v) { l.push_back(ch); l.push_back(116); be(l, (uint32_t)lroundf(v * 100), 2); }
static void curr(Lpp& l, uint8_t ch, float a) { l.push_back(ch); l.push_back(117); be(l, (uint32_t)lroundf(a * 1000), 2); }
static void powr(Lpp& l, uint8_t ch, float w) { l.push_back(ch); l.push_back(128); be(l, (uint32_t)lroundf(w), 2); }
static void gps(Lpp& l, uint8_t ch) {
  l.push_back(ch);
  l.push_back(136);
  be(l, (uint32_t)(int32_t)(40.7128f * 10000), 3);
  be(l, (uint32_t)(int32_t)(-74.0060f * 10000), 3);
  be(l, 1234, 3);
}

static const char* nameOf(void*, uint8_t ch) {
  switch (ch) {
    case 2: return "BME280";
    case 3: return "INA219";
    case 4: return "BME680+BSEC";
    case 5: return "INA3221";
    case 6: return "INA3221";
  }
  return nullptr;
}

static std::string fmt(const Lpp& l, bool mcu, float mt, size_t cap = 160) {
  char out[512];
  memset(out, 0x7f, sizeof(out));
  size_t n = sensorReadFormat(l.empty() ? nullptr : &l[0], l.size(), nameOf, nullptr, mcu, mt, out, cap);
  if (n >= cap) return "OVERFLOW";
  if (out[n] != 0) return "NOT TERMINATED";
  if (strlen(out) != n) return "LENGTH MISMATCH";
  return out;
}

int main() {
  {
    Lpp l;
    temp(l, 2, 21.4f); hum(l, 2, 45.0f); pres(l, 2, 1013.2f); alt(l, 2, 32);
    expectStr("bme280 alone", fmt(l, false, 0), "temperature=21.40 humidity=45.0 pressure=1013.2 altitude=32.0");
    expectStr("bme280 + mcu", fmt(l, true, 31.254f),
              "temperature=21.40 humidity=45.0 pressure=1013.2 altitude=32.0 mcu_temperature=31.25");
  }
  {
    Lpp l;
    temp(l, 2, -3.5f);
    hum(l, 2, 99.5f);
    expectStr("negative temp", fmt(l, true, -0.04f), "temperature=-3.50 humidity=99.5 mcu_temperature=-0.04");
  }
  {
    Lpp l;
    volt(l, 3, 13.52f); curr(l, 3, 0.312f); powr(l, 3, 4);
    expectStr("ina219 power is V*A", fmt(l, false, 0), "voltage=13.52 current=0.312 power=4.218");
    Lpp l2;
    volt(l2, 3, 13.52f); powr(l2, 3, 4);
    expectStr("ina power alone is LPP watts", fmt(l2, false, 0), "voltage=13.52 power=4");
  }
  {
    Lpp l;
    temp(l, 2, 21.4f); hum(l, 2, 45.0f); temp(l, 4, 22.0f); hum(l, 4, 40.5f);
    expectStr("two sensors same type get sensor prefix", fmt(l, true, 30.0f),
              "bme280.temperature=21.40 bme280.humidity=45.0 bme680_bsec.temperature=22.00 bme680_bsec.humidity=40.5 mcu_temperature=30.00");
  }
  {
    Lpp l;
    temp(l, 2, 21.4f); volt(l, 5, 5.0f); curr(l, 5, 0.1f); volt(l, 6, 3.3f); curr(l, 6, 0.2f);
    expectStr("same sensor twice gets numbered", fmt(l, false, 0),
              "temperature=21.40 ina3221.voltage=5.00 ina3221.current=0.100 ina3221.voltage2=3.30 ina3221.current2=0.200");
  }
  {
    Lpp l;
    temp(l, 9, 10.0f); temp(l, 10, 11.0f);
    expectStr("unnamed channel uses ch number", fmt(l, false, 0), "ch09.temperature=10.00 ch10.temperature=11.00");
  }
  {
    Lpp l;
    gps(l, 1); temp(l, 2, 20.0f); gps(l, 7);
    std::string s = fmt(l, false, 0);
    expectStr("gps fields skipped", s, "temperature=20.00");
    expect("no lat/lon/gps text", s.find("lat") == std::string::npos && s.find("lon") == std::string::npos &&
                                      s.find("gps") == std::string::npos && s.find("40.7") == std::string::npos);
    Lpp g;
    gps(g, 1);
    expectStr("gps only is none", fmt(g, false, 0), "sensors: none");
  }
  {
    Lpp l;
    expectStr("empty, no mcu", fmt(l, false, 0), "sensors: none");
    expectStr("empty, mcu only", fmt(l, true, 25.5f), "mcu_temperature=25.50");
    expectStr("mcu NaN is skipped", fmt(l, true, NAN), "sensors: none");
  }
  {
    // Unknown type stops the walk without reading past it; truncated field too.
    Lpp l;
    temp(l, 2, 20.0f);
    l.push_back(3); l.push_back(250); l.push_back(0); l.push_back(0);
    temp(l, 4, 25.0f);
    expectStr("unknown type stops", fmt(l, false, 0), "temperature=20.00");
    Lpp c;
    temp(c, 2, 20.0f);
    c.push_back(3); c.push_back(103); c.push_back(0);
    expectStr("cut field dropped", fmt(c, false, 0), "temperature=20.00");
  }
  {
    // Truncation keeps whole readings and valid text at every cap.
    Lpp l;
    temp(l, 2, 21.4f); hum(l, 2, 45.0f); pres(l, 2, 1013.2f); alt(l, 2, 32);
    volt(l, 3, 13.52f); curr(l, 3, 0.312f); powr(l, 3, 4);
    std::string full = fmt(l, true, 31.25f, 512);
    bool ok = true;
    for (size_t cap = 18; cap <= 160; cap++) {
      std::string s = fmt(l, true, 31.25f, cap);
      if (s == "OVERFLOW" || s == "NOT TERMINATED" || s == "LENGTH MISMATCH") { ok = false; break; }
      if (s.size() >= cap) { ok = false; break; }
      // every token must be name=number and a prefix of the full reply
      if (full.compare(0, s.size(), s) != 0) { ok = false; break; }
      if (s.size() < full.size() && full[s.size()] != ' ') { ok = false; break; }
      size_t p = 0;
      while (p < s.size()) {
        size_t e = s.find(' ', p);
        if (e == std::string::npos) e = s.size();
        std::string tok = s.substr(p, e - p);
        size_t eq = tok.find('=');
        if (eq == std::string::npos || eq + 1 >= tok.size()) { ok = false; break; }
        for (size_t i = eq + 1; i < tok.size(); i++)
          if (!((tok[i] >= '0' && tok[i] <= '9') || tok[i] == '.' || (i == eq + 1 && tok[i] == '-'))) ok = false;
        p = e + 1;
      }
      if (!ok) break;
    }
    expect("truncation never cuts a reading or number", ok);
    std::string small = fmt(l, true, 31.25f, 40);
    expectStr("cap 40 keeps two whole readings", small, "temperature=21.40 humidity=45.0");
  }
  {
    // 16 INA3221-style channels worth of fields still fits the 160 byte CLI buffer cleanly.
    Lpp l;
    for (uint8_t ch = 2; ch < 17; ch++) { volt(l, ch, 12.34f); curr(l, ch, 1.234f); }
    std::string s = fmt(l, true, 20.0f);
    expect("big reply terminated and under cap", s.size() < 160 && s != "OVERFLOW" && s != "NOT TERMINATED");
  }
  {
    // Redaction in the portal path turns 4+ decimals into [pos]; our decimals stay <= 3.
    Lpp l;
    volt(l, 3, 13.52f); curr(l, 3, 0.312f); powr(l, 3, 4);
    std::string s = fmt(l, true, 31.254f);
    size_t maxFrac = 0;
    for (size_t i = 0; i < s.size(); i++)
      if (s[i] == '.') {
        size_t k = i + 1;
        while (k < s.size() && s[k] >= '0' && s[k] <= '9') k++;
        if (k - i - 1 > maxFrac) maxFrac = k - i - 1;
      }
    expect("at most 3 decimals (remoteRedact keeps it)", maxFrac <= 3);
  }
  printf(gFail ? "FAILED %d\n" : "ALL PASS\n", gFail);
  return gFail ? 1 : 0;
}
