#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

// Compiled into the stock repeater image as an empty unit when LTE_CHECKIN is off.
#if defined(LTE_CHECKIN) && LTE_CHECKIN

// RAK5860 WIS_PWRKEY is active-high (RAK datasheet). Arduino pin WB_IO1 = nRF P0.17.
#ifndef LTE_PWRKEY_PIN
#define LTE_PWRKEY_PIN WB_IO1
#endif

// WB_IO2 is the RAK19007 3V3_S load switch. On the RAK5860 that rail biases the
// GNSS active antenna. This build holds it LOW.
#ifndef LTE_GNSS_PWR_PIN
#define LTE_GNSS_PWR_PIN WB_IO2
#endif

// GUESS, not continuity-checked (RF Bench rak-tree-repeater README, 2026-12-01):
// RAK5860 connector pin 35 WIS_RI -> RAK19007 I2C2_SDA -> nRF P0.24 (WB_I2C2_SDA).
// Pass -DLTE_RI_NONE=1 to omit the pin and wake on UART RX instead.
#ifndef LTE_RI_NONE
#ifndef LTE_RI_PIN
#define LTE_RI_PIN WB_I2C2_SDA
#endif
#endif

// Non-blocking Quectel BG77 AT engine. poll() does not busy-wait.
class BG77Modem {
public:
  enum class Status : uint8_t {
    None,
    Pending,
    Ok,
    Prompt,     // SMS "> " prompt
    Connect,    // CONNECT (HTTP URL/body/read)
    Urc,        // armed URC prefix seen (+QHTTPPOST, +QHTTPREAD, ...)
    Error,
    Timeout,
    PowerDown
  };

  void begin();
  void poll();

  bool startPowerOn();
  void requestShutdown();
  void forceOff();

  // 3V3_S / GNSS active-antenna bias on WB_IO2 (P1.02). Default LOW.
  void setGnssBias(bool on);
  bool gnssBias() const { return _gnssOn; }

  bool isOff() const;
  bool isReady() const;
  bool isBusy() const;
  bool uartIsOn() const { return _uartOn; }
  bool gotRdy() const { return _readyUrc; }

  bool startAt(const char* cmd, uint32_t timeoutMs);
  // Like startAt, but an early OK does not finish the command. Completion is the
  // first line containing urcPrefix (QHTTPREADFILE / QHTTPGET URCs arrive after OK).
  bool startAtUrc(const char* cmd, uint32_t timeoutMs, const char* urcPrefix);
  // Writes the whole payload in one call. At 115200 baud a 1.4 KB body takes
  // about 120 ms inside this call; that is one shot between LoRa polls, not a wait loop.
  // If urcPrefix is non-null, completion is the first line that contains it
  // (so a body that contains "OK" is not treated as the end).
  bool startRaw(const uint8_t* data, size_t len, uint32_t timeoutMs, const char* urcPrefix);
  // After CONNECT, keep bytes already in the buffer and complete on urcPrefix.
  bool armData(uint32_t timeoutMs, const char* urcPrefix);
  // AT+QFREAD style: find "CONNECT <n>\r\n", copy exactly n raw bytes into dest,
  // then wait for OK. n may be shorter than requested. Overflow or a missing
  // length is Error. The caller must poll until takeStatus() leaves Pending;
  // a 4 KB payload does not fit the 64-byte UART ring unless poll() is spun.
  bool startCapture(const char* cmd, uint8_t* dest, uint16_t cap, uint32_t timeoutMs);
  uint16_t captureLen() const { return _capGot; }
  bool captureActive() const { return _st == St::Capture; }
  // Drop unread UART bytes for up to ms (resync after a bad QFREAD frame).
  void drainFor(uint32_t ms);

  Status takeStatus();
  const char* response() const { return _rx; }

  // +CMTI: "SM",<index> captured even while another command is in flight.
  bool takeCmti(int* index);
  bool takeRiWake();
  void enableRiWake(bool on);
  static bool riPinConfigured();

  void uartBegin();
  void pinsQuiet();

private:
  enum class St : uint8_t {
    Off,
    PulseOn,
    WaitRdy,
    Ready,
    WaitAt,
    DrainData,
    DrainThenOff,
    QpowdWait,
    PulseOff,
    Capture
  };

  enum class CapPh : uint8_t { Head, Body, Tail };

  St _st = St::Off;
  Status _status = Status::None;
  uint32_t _t0 = 0;
  uint32_t _deadline = 0;
  bool _readyUrc = false;
  bool _uartOn = false;
  bool _gnssOn = false;
  int _cmti = -1;
  bool _cmtiFresh = false;

  char _rx[1900];
  uint16_t _rxLen = 0;
  uint16_t _lineStart = 0;
  char _urc[24];

  uint8_t* _capDst = nullptr;
  uint16_t _capCap = 0;
  uint16_t _capNeed = 0;
  uint16_t _capGot = 0;
  bool _capOverflow = false;
  CapPh _capPh = CapPh::Head;
  char _capHead[160];
  uint16_t _capHeadN = 0;
  char _capTail[48];
  uint16_t _capTailN = 0;

  void clearRx();
  void feed();
  void feedCapture();
  void capByte(uint8_t c);
  void finishCapture(bool ok);
  void handleLine(const char* line);
  void finish(Status s);
  void sendQpowd();
  void noteCmti(const char* line);
};

#endif
