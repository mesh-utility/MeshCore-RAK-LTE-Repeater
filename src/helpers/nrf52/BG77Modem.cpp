#include <Arduino.h>

#if defined(LTE_CHECKIN) && LTE_CHECKIN

#include <helpers/nrf52/BG77Modem.h>
#include <nrf_gpio.h>
#include <string.h>
#include <stdio.h>

// Datasheet windows (RAK5860): ON high 500-1000 ms, OFF high 650-1500 ms.
// RAK's published TCP example uses a longer pulse that sits outside those windows.
// This driver follows the datasheet. Idle level is LOW (RAK active-high).
// BG77 HW design (hwd.txt Figure 7): PWRKEY low 500-1000 ms, UART active
// >= 2.5 s after the pulse starts. RDY is the UART-active event. The USIM
// interface is up only after the module has booted; +CPIN / +QUSIM settle
// after RDY, so Ready is held kSettleMs past RDY before the first AT.
static const uint32_t kPwrOnMs = 800;
// A PWRKEY pulse TOGGLES the BG77: an ~800 ms pulse turns an off module on and an
// on module off, and so does a 1200 ms pulse (it is inside the 500-1500 ms range
// the module accepts). The driver therefore never chains two pulses blindly; it
// sends one, then reads what the module did (RDY = it came on, POWERED DOWN = it
// was on and went off, so wait kMinOffMs and pulse once more).
static const uint32_t kReadyMs = 25000;
static const uint32_t kSettleMs = 2000;
static const uint32_t kProbeMs = 2500;
// After POWERED DOWN or the end of the off pulse, wait before PWRKEY high.
// An immediate re-power can leave the USIM interface half initialised.
// Quectel suggests at least 1 s after POWERED DOWN; this floor is 3 s.
static const uint32_t kMinOffMs = 3000;

#if defined(LTE_RI_PIN)
static volatile uint8_t g_riFlag = 0;
static void lteRiIsr() { g_riFlag = 1; }
#endif

bool BG77Modem::riPinConfigured() {
#if defined(LTE_RI_PIN)
  return true;
#else
  return false;
#endif
}

void BG77Modem::clearRx() {
  _rxLen = 0;
  _lineStart = 0;
  _rx[0] = 0;
}

// Same rule as pushRecvDataLen in PushWake.cpp. Kept here so the modem
// driver does not include the example headers. -1 is not a recv URC.
// 0 is buffer mode (no length). Otherwise the direct-push byte count.
static int recvPayloadLen(const char* line) {
  if (!line) return -1;
  const char* u = strstr(line, "+QIURC:");
  if (!u) return -1;
  u += 7;
  while (*u == ' ' || *u == '\t') u++;
  if (strncmp(u, "\"recv\"", 6) != 0) return -1;
  u += 6;
  while (*u == ' ') u++;
  if (*u != ',') return 0;
  u++;
  while (*u == ' ') u++;
  if (*u < '0' || *u > '9') return 0;
  while (*u >= '0' && *u <= '9') u++;
  while (*u == ' ') u++;
  if (*u != ',') return 0;
  u++;
  while (*u == ' ') u++;
  if (*u < '0' || *u > '9') return 0;
  int n = 0;
  while (*u >= '0' && *u <= '9') {
    n = n * 10 + (*u - '0');
    if (n > 1500) return 1500;
    u++;
  }
  return n;
}

void BG77Modem::noteIdleLine(const char* line) {
  if (!line || !line[0]) return;
  if (!strstr(line, "+QIURC:") && !strstr(line, "+QIOPEN:") && !strstr(line, "+CEREG:") && !strstr(line, "+QPING:")) return;
  if (strstr(line, "+QIURC: \"pdpdeact\"")) _pdpDeactSeq++;
  int raw = recvPayloadLen(line);
  if (raw > 0) _rawLeft = (uint16_t)raw;
  size_t L = strlen(line);
  while (_idleN + L + 2 >= sizeof(_idle) && _idleN > 0) {
    char* nl = strchr(_idle, '\n');
    if (!nl) {
      _idleN = 0;
      _idle[0] = 0;
      break;
    }
    uint16_t drop = (uint16_t)(nl - _idle + 1);
    memmove(_idle, _idle + drop, _idleN - drop);
    _idleN = (uint16_t)(_idleN - drop);
    _idle[_idleN] = 0;
  }
  if (_idleN + L + 2 >= sizeof(_idle)) return;
  memcpy(_idle + _idleN, line, L);
  _idleN = (uint16_t)(_idleN + L);
  _idle[_idleN++] = '\n';
  _idle[_idleN] = 0;
}

void BG77Modem::cancelAt() {
  if (_st == St::WaitAt || _st == St::DrainData) finish(Status::Timeout);
  else if (_st == St::Capture) finishCapture(false);
}

bool BG77Modem::takeIdleUrc(char* dst, size_t cap) {
  if (!dst || cap == 0) return false;
  dst[0] = 0;
  if (_idleN == 0) return false;
  size_t n = _idleN;
  if (n >= cap) n = cap - 1;
  memcpy(dst, _idle, n);
  dst[n] = 0;
  _idleN = 0;
  _idle[0] = 0;
  return true;
}

void BG77Modem::consumeIdle() {
  // Parse complete lines already in the UART before the next AT clears them.
  for (int i = 0; i < 40 && (Serial1.available() || _rawLeft); i++) {
    if (!Serial1.available()) break;
    feed();
  }
  int drain = 0;
  while (Serial1.available() && drain++ < 1600) {
    char c = (char)Serial1.read();
    if (_rawLeft) _rawLeft--;
    (void)c;
  }
}

void BG77Modem::setGnssBias(bool on) {
  pinMode(LTE_GNSS_PWR_PIN, OUTPUT);
  digitalWrite(LTE_GNSS_PWR_PIN, on ? HIGH : LOW);
  _gnssOn = on;
}

void BG77Modem::begin() {
  setGnssBias(false);
  pinMode(LTE_PWRKEY_PIN, OUTPUT);
  digitalWrite(LTE_PWRKEY_PIN, LOW);
  pinsQuiet();
  enableRiWake(false);
  _st = St::Off;
  _status = Status::None;
  _readyUrc = false;
  _rebootWait = false;
  _offMs = 0;
  _repulsed = false;
  _idleN = 0;
  _idle[0] = 0;
  _rawLeft = 0;
  clearRx();
}

void BG77Modem::beginPulse(uint32_t now) {
  pinMode(LTE_PWRKEY_PIN, OUTPUT);
  digitalWrite(LTE_PWRKEY_PIN, HIGH);
  _t0 = now;
  _readyUrc = false;
  _rebootWait = false;
  _status = Status::Pending;
  _st = St::PulseOn;
  clearRx();
}

void BG77Modem::uartBegin() {
  Serial1.setPins(PIN_SERIAL1_RX, PIN_SERIAL1_TX);
  Serial1.begin(115200);
  _uartOn = true;
}

void BG77Modem::pinsQuiet() {
  if (_uartOn) {
    Serial1.end();
    _uartOn = false;
  }
  // Disconnect the input buffer so the idle translator does not leak.
  nrf_gpio_cfg_default(digitalPinToPinName(PIN_SERIAL1_RX));
  nrf_gpio_cfg_default(digitalPinToPinName(PIN_SERIAL1_TX));
}

void BG77Modem::enableRiWake(bool on) {
#if defined(LTE_RI_PIN)
  if (on) {
    g_riFlag = 0;
    // GUESS: BG77 RI pulses active-low. Pull-up, falling edge.
    pinMode(LTE_RI_PIN, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(LTE_RI_PIN), lteRiIsr, FALLING);
  } else {
    detachInterrupt(digitalPinToInterrupt(LTE_RI_PIN));
    g_riFlag = 0;
  }
#else
  (void)on;
#endif
}

bool BG77Modem::takeRiWake() {
#if defined(LTE_RI_PIN)
  if (!g_riFlag) return false;
  g_riFlag = 0;
  return true;
#else
  return false;
#endif
}

bool BG77Modem::isOff() const { return _st == St::Off; }
bool BG77Modem::isReady() const { return _st == St::Ready; }
bool BG77Modem::isUp() const {
  return _st == St::Ready || _st == St::WaitAt || _st == St::DrainData || _st == St::Capture;
}

bool BG77Modem::isBusy() const {
  return _st != St::Off && _st != St::Ready;
}

void BG77Modem::finish(Status s) {
  _status = s;
  if (_st == St::PulseOff || _st == St::Off || _st == St::OffGap || _st == St::Probe) return;
  _st = St::Ready;
}

bool BG77Modem::startPowerOn() {
  if (_st == St::Ready) return true;
  if (_st == St::Probe || _st == St::OffGap || _st == St::PulseOn || _st == St::PulseOff ||
      _st == St::WaitRdy || _st == St::Settle)
    return true;
  if (_st != St::Off) return false;
  _repulsed = false;
  enableRiWake(false);
  // GNSS bias stays as the caller left it. lte gps drives it HIGH after RDY.
  pinMode(LTE_PWRKEY_PIN, OUTPUT);
  digitalWrite(LTE_PWRKEY_PIN, LOW);
  uint32_t now = millis();
  if (_offMs != 0) {
    uint32_t elapsed = (uint32_t)(now - _offMs);
    if (elapsed < kMinOffMs) {
      _readyUrc = false;
      _rebootWait = false;
      _status = Status::Pending;
      _st = St::OffGap;
      _t0 = now + (kMinOffMs - elapsed);
      clearRx();
      return true;
    }
  }
  // Module may already be on (MCU reset, previous session never powered it
  // down). An on-pulse would toggle it off. Ask AT first.
  uartBegin();
  clearRx();
  Serial1.print("AT\r");
  _readyUrc = false;
  _rebootWait = false;
  _status = Status::Pending;
  _st = St::Probe;
  _t0 = now;
  _deadline = now + kProbeMs;
  return true;
}

void BG77Modem::startRecoverCycle() {
  if (_st == St::PulseOff || _st == St::OffGap || _st == St::PulseOn) return;
  enableRiWake(false);
  setGnssBias(false);
  pinMode(LTE_PWRKEY_PIN, OUTPUT);
  digitalWrite(LTE_PWRKEY_PIN, LOW);
  _repulsed = false;
  uint32_t now = millis();
  // One pulse only. If the module was off it comes on (RDY). If it was on it
  // powers down (POWERED DOWN) and handleLine() pulses it back on after
  // kMinOffMs, once per cycle. Never off pulse + gap + on pulse: on a module
  // that is really off that turns it on and then straight back off.
  if (_offMs != 0) {
    uint32_t elapsed = (uint32_t)(now - _offMs);
    if (elapsed < kMinOffMs) {
      _readyUrc = false;
      _rebootWait = false;
      _status = Status::Pending;
      _st = St::OffGap;
      _t0 = now + (kMinOffMs - elapsed);
      clearRx();
      return;
    }
  }
  if (!_uartOn) uartBegin();
  beginPulse(now);
}

void BG77Modem::armRebootWait() {
  _rebootWait = true;
  _readyUrc = false;
  if (!_uartOn) uartBegin();
  clearRx();
  _st = St::WaitRdy;
  _deadline = millis() + kReadyMs;
  _status = Status::None;
}

void BG77Modem::expectReboot() {
  _rebootWait = true;
  _readyUrc = false;
}

bool BG77Modem::startAtN(const char* cmd, size_t n, uint32_t timeoutMs) {
  if (_st != St::Ready || !cmd || n == 0) return false;
  if (!_uartOn) uartBegin();
  consumeIdle();
  clearRx();
  _urc[0] = 0;
  _status = Status::Pending;
  _st = St::WaitAt;
  _deadline = millis() + timeoutMs;
  Serial1.write((const uint8_t*)cmd, n);
  Serial1.print('\r');
  return true;
}

bool BG77Modem::startAt(const char* cmd, uint32_t timeoutMs) {
  if (!cmd || !cmd[0]) return false;
  return startAtN(cmd, strlen(cmd), timeoutMs);
}

bool BG77Modem::startAtUrc(const char* cmd, uint32_t timeoutMs, const char* urcPrefix) {
  if (_st != St::Ready || !urcPrefix || !urcPrefix[0]) return false;
  if (!_uartOn) uartBegin();
  consumeIdle();
  clearRx();
  strncpy(_urc, urcPrefix, sizeof(_urc) - 1);
  _urc[sizeof(_urc) - 1] = 0;
  _status = Status::Pending;
  _deadline = millis() + timeoutMs;
  // DrainData ignores a leading OK and completes on urcPrefix or ERROR.
  _st = St::DrainData;
  Serial1.print(cmd);
  Serial1.print('\r');
  return true;
}

void BG77Modem::drainFor(uint32_t ms) {
  if (!_uartOn) return;
  uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < ms) {
    while (Serial1.available()) Serial1.read();
  }
  clearRx();
}

void BG77Modem::finishCapture(bool ok) {
  snprintf(_rx, sizeof(_rx), "CONNECT %u\n%s", (unsigned)_capGot, ok ? "OK" : "ERROR");
  _rxLen = (uint16_t)strlen(_rx);
  _lineStart = _rxLen;
  _capPh = CapPh::Head;
  _capHeadN = 0;
  _capTailN = 0;
  finish(ok ? Status::Ok : Status::Error);
}

void BG77Modem::capByte(uint8_t c) {
  if (_st != St::Capture) return;
  if (_capPh == CapPh::Head) {
    if (_capHeadN + 1 >= sizeof(_capHead)) {
      memmove(_capHead, _capHead + 32, _capHeadN - 32);
      _capHeadN = (uint16_t)(_capHeadN - 32);
    }
    _capHead[_capHeadN++] = (char)c;
    _capHead[_capHeadN] = 0;
    bool errLine = strstr(_capHead, "+CME ERROR") || strstr(_capHead, "+CMS ERROR");
    if (!errLine) {
      if (_capHeadN >= 5 && strcmp(_capHead + _capHeadN - 5, "ERROR") == 0) errLine = true;
      if (strstr(_capHead, "\nERROR")) errLine = true;
    }
    if (errLine) {
      finishCapture(false);
      return;
    }
    char* conn = strstr(_capHead, _capKey);
    if (!conn) return;
    char* p = conn + strlen(_capKey);
    while (*p == ' ') p++;
    if (*p == 0) return;
    if (*p < '0' || *p > '9') {
      finishCapture(false);
      return;
    }
    uint32_t n = 0;
    while (*p >= '0' && *p <= '9') {
      n = n * 10u + (uint32_t)(*p - '0');
      if (n > 8192u) {
        finishCapture(false);
        return;
      }
      p++;
    }
    if (*p == 0) return;
    if (*p == '\r') {
      p++;
      if (*p == 0) return;
    }
    if (*p != '\n') {
      finishCapture(false);
      return;
    }
    p++;
    _capOverflow = (n > _capCap);
    _capNeed = (uint16_t)n;
    _capGot = 0;
    _capPh = (_capNeed == 0) ? CapPh::Tail : CapPh::Body;
    _capTailN = 0;
    _capTail[0] = 0;
    char* rest = p;
    // Replay bytes that arrived in the same buffer after the CONNECT line.
    while (*rest && _st == St::Capture) capByte((uint8_t)*rest++);
    return;
  }
  if (_capPh == CapPh::Body) {
    if (!_capOverflow && _capGot < _capCap && _capDst) _capDst[_capGot] = c;
    _capGot++;
    if (_capGot >= _capNeed) {
      _capPh = CapPh::Tail;
      _capTailN = 0;
      _capTail[0] = 0;
    }
    return;
  }
  if (_capTailN + 1 < sizeof(_capTail)) {
    _capTail[_capTailN++] = (char)c;
    _capTail[_capTailN] = 0;
  } else {
    memmove(_capTail, _capTail + 16, _capTailN - 16);
    _capTailN = (uint16_t)(_capTailN - 16);
    _capTail[_capTailN++] = (char)c;
    _capTail[_capTailN] = 0;
  }
  if (strstr(_capTail, "ERROR")) {
    finishCapture(false);
    return;
  }
  if (strstr(_capTail, "OK")) finishCapture(!_capOverflow);
}

void BG77Modem::feedCapture() {
  if (!_uartOn) return;
  int nread = 0;
  while (Serial1.available() && nread < 512 && _st == St::Capture) {
    nread++;
    capByte((uint8_t)Serial1.read());
  }
}

bool BG77Modem::startCaptureKey(const char* cmd, uint8_t* dest, uint16_t cap, uint32_t timeoutMs, const char* key) {
  if (!startCapture(cmd, dest, cap, timeoutMs)) return false;
  _capKey = (key && key[0]) ? key : "CONNECT";
  return true;
}

bool BG77Modem::startCapture(const char* cmd, uint8_t* dest, uint16_t cap, uint32_t timeoutMs) {
  if (_st != St::Ready || !cmd || !dest || cap == 0) return false;
  _capKey = "CONNECT";
  if (!_uartOn) uartBegin();
  consumeIdle();
  clearRx();
  _urc[0] = 0;
  _capDst = dest;
  _capCap = cap;
  _capNeed = 0;
  _capGot = 0;
  _capOverflow = false;
  _capPh = CapPh::Head;
  _capHeadN = 0;
  _capHead[0] = 0;
  _capTailN = 0;
  _capTail[0] = 0;
  _status = Status::Pending;
  _deadline = millis() + timeoutMs;
  _st = St::Capture;
  Serial1.print(cmd);
  Serial1.print('\r');
  return true;
}

bool BG77Modem::startRaw(const uint8_t* data, size_t len, uint32_t timeoutMs, const char* urcPrefix) {
  if (_st != St::Ready) return false;
  if (!_uartOn) uartBegin();
  consumeIdle();
  clearRx();
  // One blocking write. See the header note on duration.
  Serial1.write(data, len);
  _status = Status::Pending;
  _deadline = millis() + timeoutMs;
  if (urcPrefix && urcPrefix[0]) {
    strncpy(_urc, urcPrefix, sizeof(_urc) - 1);
    _urc[sizeof(_urc) - 1] = 0;
    _st = St::DrainData;
  } else {
    _urc[0] = 0;
    _st = St::WaitAt;
  }
  return true;
}

bool BG77Modem::armData(uint32_t timeoutMs, const char* urcPrefix) {
  if (_st != St::Ready || !urcPrefix) return false;
  strncpy(_urc, urcPrefix, sizeof(_urc) - 1);
  _urc[sizeof(_urc) - 1] = 0;
  _status = Status::Pending;
  _deadline = millis() + timeoutMs;
  _st = St::DrainData;
  if (strstr(_rx, _urc)) finish(Status::Urc);
  return true;
}

BG77Modem::Status BG77Modem::takeStatus() {
  Status s = _status;
  if (s != Status::Pending) _status = Status::None;
  return s;
}

void BG77Modem::handleLine(const char* line) {
  if (!line[0]) return;
  // Noted in Ready, Settle, and while an AT command is in flight. OK is
  // still the command result. The payload after a direct-push recv is
  // dropped in feed() via _rawLeft.
  noteIdleLine(line);

  // POWERED DOWN can arrive after a typed AT+QPOWD or as a URC.
  // A CFUN=1,1 reboot waits for RDY. Anything else is powered straight back on.
  if (strstr(line, "POWERED DOWN")) {
    if (_rebootWait) {
      digitalWrite(LTE_PWRKEY_PIN, LOW);
      _readyUrc = false;
      if (!_uartOn) uartBegin();
      _st = St::WaitRdy;
      _deadline = millis() + kReadyMs;
      _status = Status::Ok;
      return;
    }
    digitalWrite(LTE_PWRKEY_PIN, LOW);
    setGnssBias(false);
    uint32_t now = millis();
    _offMs = now ? now : 1;
    _readyUrc = false;
    _rebootWait = false;
    if (_st == St::WaitRdy) {
      // Our on pulse found the module already on and switched it off. Pulse it
      // back on after kMinOffMs, once per power-on/recover cycle (never a loop).
      if (_repulsed) {
        _st = St::Ready;
        _status = Status::None;
        return;
      }
      _repulsed = true;
      _status = Status::Pending;
      _st = St::OffGap;
      _t0 = now + kMinOffMs;
      return;
    }
    _st = St::OffGap;
    _t0 = now + kMinOffMs;
    _status = Status::PowerDown;
    return;
  }

  if (_st == St::Probe) {
    if (strcmp(line, "OK") == 0 || strstr(line, "ERROR") || strstr(line, "RDY")) {
      if (strstr(line, "RDY")) _readyUrc = true;
      _st = St::Ready;
      _status = Status::None;
    }
    return;
  }

  if (_st == St::WaitRdy) {
    if (strstr(line, "RDY")) {
      _readyUrc = true;
      _rebootWait = false;
    }
    return;
  }
  if (_st != St::WaitAt && _st != St::DrainData) return;

  if (strstr(line, "+CME ERROR") || strstr(line, "+CMS ERROR") || strcmp(line, "ERROR") == 0 ||
      strcmp(line, "SEND FAIL") == 0) {
    finish(Status::Error);
    return;
  }
  if (_st == St::DrainData) {
    if (_urc[0] && strstr(line, _urc)) finish(Status::Urc);
    return;
  }
  if (strncmp(line, "CONNECT", 7) == 0) {
    finish(Status::Connect);
    return;
  }
  if (_urc[0] && strstr(line, _urc)) {
    finish(Status::Urc);
    return;
  }
  if (strcmp(line, "OK") == 0) {
    finish(Status::Ok);
  }
}

void BG77Modem::feed() {
  if (!_uartOn) return;
  int nread = 0;
  while (Serial1.available() && nread < 64) {
    nread++;
    char c = (char)Serial1.read();
    if (_rawLeft) {
      _rawLeft--;
      continue;
    }
    if (_rxLen + 2 >= sizeof(_rx)) {
      uint16_t drop = 256;
      if (drop > _rxLen) drop = _rxLen;
      memmove(_rx, _rx + drop, _rxLen - drop);
      _rxLen -= drop;
      if (_lineStart >= drop) _lineStart = (uint16_t)(_lineStart - drop);
      else _lineStart = 0;
    }
    _rx[_rxLen++] = c;
    _rx[_rxLen] = 0;

    if (c != '\n') continue;
    uint16_t end = (uint16_t)(_rxLen - 1);
    uint16_t s = _lineStart;
    _lineStart = _rxLen;
    char line[200];
    uint16_t n = 0;
    for (uint16_t i = s; i < end && n + 1 < sizeof(line); i++) {
      if (_rx[i] != '\r') line[n++] = _rx[i];
    }
    line[n] = 0;
    handleLine(line);
  }
}

void BG77Modem::poll() {
  uint32_t now = millis();
  switch (_st) {
    case St::Off:
    case St::Ready:
      feed();
      break;
    case St::Probe:
      feed();
      // No AT in kProbeMs: the module is off (or wedged). One on pulse, then read
      // the result in WaitRdy; see startRecoverCycle() for why never two.
      if (_st == St::Probe && (int32_t)(now - _deadline) >= 0) beginPulse(now);
      break;
    case St::OffGap:
      if ((int32_t)(now - _t0) >= 0) beginPulse(now);
      break;
    case St::PulseOn:
      if ((uint32_t)(now - _t0) >= kPwrOnMs) {
        digitalWrite(LTE_PWRKEY_PIN, LOW);
        uartBegin();
        clearRx();
        _readyUrc = false;
        _st = St::WaitRdy;
        _deadline = now + kReadyMs;
      }
      break;
    case St::WaitRdy:
      feed();
      if (_readyUrc) {
        // +CPIN / +QUSIM follow RDY. Hold AT until they can settle.
        _st = St::Settle;
        _t0 = now;
      } else if ((int32_t)(now - _deadline) >= 0) {
        // No RDY in 25 s. The extra settle would only delay a dead modem.
        _st = St::Ready;
        _status = Status::None;
      }
      break;
    case St::Settle:
      feed();
      if ((uint32_t)(now - _t0) >= kSettleMs) {
        _st = St::Ready;
        _status = Status::None;
      }
      break;
    case St::WaitAt:
    case St::DrainData:
      feed();
      if (_st != St::Ready && (int32_t)(now - _deadline) >= 0) finish(Status::Timeout);
      break;
    case St::Capture:
      feedCapture();
      if (_st == St::Capture && (int32_t)(now - _deadline) >= 0) finishCapture(false);
      break;
    case St::PulseOff: // unused: recover is a single on pulse now
      break;
  }
}

#endif
