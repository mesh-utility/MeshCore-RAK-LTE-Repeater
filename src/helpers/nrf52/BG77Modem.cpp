#include <Arduino.h>

#if defined(LTE_CHECKIN) && LTE_CHECKIN

#include <helpers/nrf52/BG77Modem.h>
#include <nrf_gpio.h>
#include <string.h>
#include <stdio.h>

// Datasheet windows (RAK5860): ON high 500-1000 ms, OFF high 650-1500 ms.
// RAK's published TCP example uses a longer pulse that sits outside those windows.
// This driver follows the datasheet. Idle level is LOW (RAK active-high).
static const uint32_t kPwrOnMs = 800;
static const uint32_t kPwrOffMs = 1000;
static const uint32_t kReadyMs = 25000;
static const uint32_t kQpowdMs = 15000;
static const uint32_t kOnLatchMs = 450;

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

void BG77Modem::noteCmti(const char* line) {
  const char* p = strstr(line, "+CMTI:");
  if (!p) return;
  const char* comma = strrchr(p, ',');
  if (!comma) return;
  _cmti = atoi(comma + 1);
  _cmtiFresh = true;
}

bool BG77Modem::takeCmti(int* index) {
  if (!_cmtiFresh) return false;
  _cmtiFresh = false;
  if (index) *index = _cmti;
  return true;
}

bool BG77Modem::isOff() const { return _st == St::Off; }
bool BG77Modem::isReady() const { return _st == St::Ready; }

bool BG77Modem::isBusy() const {
  return _st != St::Off && _st != St::Ready;
}

void BG77Modem::finish(Status s) {
  _status = s;
  if (_st == St::QpowdWait || _st == St::PulseOff || _st == St::Off) return;
  _st = St::Ready;
}

bool BG77Modem::startPowerOn() {
  if (_st != St::Off && _st != St::Ready) return false;
  enableRiWake(false);
  // GNSS bias stays as the caller left it. Check-in and lte test keep it LOW
  // (set in begin / shutdown). lte gps drives it HIGH after RDY.
  pinMode(LTE_PWRKEY_PIN, OUTPUT);
  digitalWrite(LTE_PWRKEY_PIN, HIGH);
  _t0 = millis();
  _readyUrc = false;
  _status = Status::Pending;
  _st = St::PulseOn;
  clearRx();
  return true;
}

void BG77Modem::sendQpowd() {
  if (!_uartOn) uartBegin();
  int drain = 0;
  while (Serial1.available() && drain++ < 64) Serial1.read();
  clearRx();
  Serial1.print("AT+QPOWD=1\r");
  _urc[0] = 0;
  _st = St::QpowdWait;
  _status = Status::Pending;
  _deadline = millis() + kQpowdMs;
}

void BG77Modem::requestShutdown() {
  if (_st == St::Off || _st == St::PulseOff || _st == St::QpowdWait) return;
  setGnssBias(false);
  enableRiWake(false);
  if (_st == St::PulseOn && (uint32_t)(millis() - _t0) < kOnLatchMs) {
    // Released before the on-latch. Do not send AT.
    digitalWrite(LTE_PWRKEY_PIN, LOW);
    pinsQuiet();
    _st = St::Off;
    _status = Status::PowerDown;
    return;
  }
  if (_st == St::DrainData) {
    _st = St::DrainThenOff;
    _t0 = millis();
    return;
  }
  // Drop a binary QFREAD capture and power off. The UART is back in command mode
  // after OK; if we are still in the body, QPOWD may be ignored and the pump's
  // off-pulse is the fallback.
  sendQpowd();
}

void BG77Modem::forceOff() {
  if (_st == St::Off || _st == St::PulseOff) return;
  setGnssBias(false);
  enableRiWake(false);
  // Module is still up. Datasheet off-pulse, then release LOW.
  // Do not use this after POWERED DOWN: a high pulse would turn the module back on.
  pinMode(LTE_PWRKEY_PIN, OUTPUT);
  digitalWrite(LTE_PWRKEY_PIN, HIGH);
  _t0 = millis();
  _st = St::PulseOff;
  _status = Status::Pending;
}

bool BG77Modem::startAt(const char* cmd, uint32_t timeoutMs) {
  if (_st != St::Ready) return false;
  if (!_uartOn) uartBegin();
  int drain = 0;
  while (Serial1.available() && drain++ < 64) Serial1.read();
  clearRx();
  _urc[0] = 0;
  _status = Status::Pending;
  _st = St::WaitAt;
  _deadline = millis() + timeoutMs;
  Serial1.print(cmd);
  Serial1.print('\r');
  return true;
}

bool BG77Modem::startAtUrc(const char* cmd, uint32_t timeoutMs, const char* urcPrefix) {
  if (_st != St::Ready || !urcPrefix || !urcPrefix[0]) return false;
  if (!_uartOn) uartBegin();
  int drain = 0;
  while (Serial1.available() && drain++ < 64) Serial1.read();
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
    char* conn = strstr(_capHead, "CONNECT");
    if (!conn) return;
    char* p = conn + 7;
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

bool BG77Modem::startCapture(const char* cmd, uint8_t* dest, uint16_t cap, uint32_t timeoutMs) {
  if (_st != St::Ready || !cmd || !dest || cap == 0) return false;
  if (!_uartOn) uartBegin();
  int drain = 0;
  while (Serial1.available() && drain++ < 64) Serial1.read();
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
  int drain = 0;
  while (Serial1.available() && drain++ < 64) Serial1.read();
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
  noteCmti(line);

  // POWERED DOWN can arrive after AT+QPOWD (ours or `lte at`) or as a URC.
  if (strstr(line, "POWERED DOWN")) {
    digitalWrite(LTE_PWRKEY_PIN, LOW);
    setGnssBias(false);
    pinsQuiet();
    _st = St::Off;
    _status = Status::PowerDown;
    return;
  }

  if (_st == St::WaitRdy) {
    if (strstr(line, "RDY")) _readyUrc = true;
    return;
  }
  if (_st == St::QpowdWait) {
    return;
  }
  if (_st != St::WaitAt && _st != St::DrainData) return;

  if (strstr(line, "+CME ERROR") || strstr(line, "+CMS ERROR") || strcmp(line, "ERROR") == 0) {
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

    if (_st == St::WaitAt) {
      // Quectel SMS prompt is "> " and usually has no newline.
      if (_rxLen >= 2 && _rx[_rxLen - 2] == '>' && _rx[_rxLen - 1] == ' ') {
        finish(Status::Prompt);
      }
    }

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
      if (_readyUrc || (int32_t)(now - _deadline) >= 0) {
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
    case St::DrainThenOff: {
      if (_uartOn) {
        for (int i = 0; i < 64 && Serial1.available(); i++) Serial1.read();
      }
      if ((uint32_t)(now - _t0) >= 400) sendQpowd();
      break;
    }
    case St::QpowdWait:
      feed();
      if (_st == St::QpowdWait && (int32_t)(now - _deadline) >= 0) {
        // No POWERED DOWN. Hardware off-pulse while the module is still on.
        digitalWrite(LTE_PWRKEY_PIN, HIGH);
        _t0 = now;
        _st = St::PulseOff;
      }
      break;
    case St::PulseOff:
      if ((uint32_t)(now - _t0) >= kPwrOffMs) {
        digitalWrite(LTE_PWRKEY_PIN, LOW);
        setGnssBias(false);
        pinsQuiet();
        _st = St::Off;
        _status = Status::PowerDown;
      }
      break;
  }
}

#endif
