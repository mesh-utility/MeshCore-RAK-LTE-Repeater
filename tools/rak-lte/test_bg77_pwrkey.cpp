// Host test: BG77Modem PWRKEY sequencing against a toggle-on-pulse BG77 model.
// A PWRKEY pulse of 500-1500 ms toggles the module (off->on prints RDY, on->off prints POWERED DOWN).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <deque>
#include "Arduino.h"
#include <helpers/nrf52/BG77Modem.h>

uint32_t g_ms = 0;
uint32_t millis() { return g_ms; }
static int g_key = 0;
static uint32_t g_keyT = 0;
static bool g_on = false;
static int g_pulses = 0, g_ons = 0, g_offs = 0;
static bool g_wedged = false; // on but silent to AT
static std::deque<char> g_toHost;
static uint32_t g_readyAt = 0;
static void say(const char* s) { while (*s) g_toHost.push_back(*s++); }
void pinMode(int, int) {}
void digitalWrite(int pin, int v) {
  if (pin != LTE_PWRKEY_PIN) return;
  if (v && !g_key) { g_key = 1; g_keyT = g_ms; }
  else if (!v && g_key) {
    g_key = 0;
    uint32_t w = g_ms - g_keyT;
    g_pulses++;
    if (w >= 500 && w <= 1500) {
      if (!g_on) { g_on = true; g_ons++; g_readyAt = g_ms + 3000; }
      else { g_on = false; g_wedged = false; g_offs++; say("\r\nPOWERED DOWN\r\n"); }
    }
  }
}
void attachInterrupt(int, void (*)(), int) {}
void detachInterrupt(int) {}
void nrf_gpio_cfg_default(int) {}
FakeSerial Serial1;
void FakeSerial::print(const char* s) {
  if (!strcmp(s, "AT\r") && g_on && !g_wedged && g_ms >= g_readyAt) say("\r\nOK\r\n");
}
void FakeSerial::write(const uint8_t*, size_t) {}
int FakeSerial::available() { return (int)g_toHost.size(); }
int FakeSerial::read() { char c = g_toHost.front(); g_toHost.pop_front(); return c; }

static int fails = 0;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL %s\n", m); fails++; } else printf("ok   %s\n", m); } while (0)

static void reset(bool on, bool wedged) {
  g_ms = 100000; g_key = 0; g_on = on; g_wedged = wedged; g_pulses = g_ons = g_offs = 0;
  g_toHost.clear(); g_readyAt = 0;
}
static bool run(BG77Modem& m, uint32_t maxMs) {
  for (uint32_t t = 0; t < maxMs; t += 10) {
    g_ms += 10;
    if (g_on && g_readyAt && g_ms == g_readyAt - 2990 && !g_wedged && g_toHost.empty()) say("\r\nRDY\r\n");
    m.poll();
    if (m.isReady()) return true;
  }
  return false;
}

int main() {
  { // cold boot, module OFF: exactly one on pulse, module ends up ON and ready
    reset(false, false);
    BG77Modem m; m.begin();
    m.startPowerOn();
    bool ok = run(m, 60000);
    CHECK(ok && g_on, "cold boot, module off: ends on and ready");
    CHECK(g_pulses == 1 && g_ons == 1 && g_offs == 0, "cold boot, module off: exactly one pulse");
  }
  { // module already ON (MCU reset): AT probe answers, no pulse at all
    reset(true, false);
    BG77Modem m; m.begin();
    m.startPowerOn();
    bool ok = run(m, 60000);
    CHECK(ok && g_on && g_pulses == 0, "module already on: no pulse");
  }
  { // recover with module OFF: one pulse, comes on
    reset(false, false);
    BG77Modem m; m.begin();
    m.startRecoverCycle();
    bool ok = run(m, 60000);
    CHECK(ok && g_on && g_pulses == 1, "recover, module off: one pulse, ends on");
  }
  { // recover with module wedged ON: off by first pulse (POWERED DOWN), back on after 3 s
    reset(true, true);
    BG77Modem m; m.begin();
    m.startRecoverCycle();
    bool ok = run(m, 90000);
    CHECK(ok && g_on && g_pulses == 2 && g_offs == 1 && g_ons == 1, "recover, wedged on: off then on, two pulses");
  }
  { // power-on with module wedged ON (AT probe silent): probe timeout pulse turns it off, then on once
    reset(true, true);
    BG77Modem m; m.begin();
    m.startPowerOn();
    bool ok = run(m, 120000);
    CHECK(ok && g_on && g_pulses == 2, "cold start, wedged on: re-pulsed once, ends on");
  }
  { // pdpdeact URC: counted in any state without eating the idle buffer; cancelAt ends the command in flight
    reset(true, false);
    BG77Modem m; m.begin();
    m.startPowerOn();
    bool ok = run(m, 60000);
    CHECK(ok && m.pdpDeactSeq() == 0, "ready, no pdpdeact yet");
    say("\r\n+QIURC: \"pdpdeact\",1\r\n");
    m.poll();
    CHECK(m.pdpDeactSeq() == 1, "pdpdeact URC while idle is counted");
    char idle[200];
    CHECK(m.takeIdleUrc(idle, sizeof(idle)) && strstr(idle, "pdpdeact"), "pdpdeact URC still reaches the idle buffer");
    CHECK(m.startAt("AT+QIOPEN", 20000), "command started");
    say("\r\n+QIURC: \"pdpdeact\",1\r\n");
    m.poll();
    CHECK(m.pdpDeactSeq() == 2, "pdpdeact URC during a command is counted");
    CHECK(m.takeStatus() == BG77Modem::Status::Pending, "command still pending");
    m.cancelAt();
    CHECK(m.takeStatus() == BG77Modem::Status::Timeout && m.isReady(), "cancelAt ends it now, result Timeout, ready again");
    say("\r\nOK\r\n");  // the late reply of the cancelled command
    m.poll();
    CHECK(m.isReady() && m.takeStatus() == BG77Modem::Status::None, "late reply ignored");
    CHECK(m.startAt("AT+QIACT?", 8000), "next command starts");
    say("\r\n+QIURC: \"closed\",5\r\n");
    m.poll();
    CHECK(m.pdpDeactSeq() == 2, "other URCs are not counted");
  }
  printf(fails ? "FAILED %d\n" : "PASS all BG77 pwrkey cases\n", fails);
  return fails ? 1 : 0;
}
