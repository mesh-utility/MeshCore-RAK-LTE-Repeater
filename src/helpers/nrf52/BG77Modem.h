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
    Connect,    // CONNECT (HTTP URL/body/read)
    Urc,        // armed URC prefix seen (+QHTTPPOST, +QHTTPREAD, ...)
    Error,
    Timeout,
    PowerDown
  };

  void begin();
  void poll();

  // From Off: probe AT. An answer means the module is already on (no PWRKEY).
  // No answer starts one off-then-on cycle. Ready is left Ready (a pulse would
  // toggle a running BG77 off). Never stays off.
  bool startPowerOn();
  // PWRKEY off pulse, 3 s gap, then the on pulse. Always ends by powering on.
  // There is no public power-off-and-stay-off.
  void startRecoverCycle();

  // 3V3_S / GNSS active-antenna bias on WB_IO2 (P1.02). Default LOW.
  void setGnssBias(bool on);
  bool gnssBias() const { return _gnssOn; }

  bool isOff() const;
  bool isReady() const;
  // Powered and through RDY: idle or with an AT command in flight. False while off or powering.
  bool isUp() const;
  bool isBusy() const;
  bool uartIsOn() const { return _uartOn; }
  bool gotRdy() const { return _readyUrc; }

  // After AT+CFUN=1,1 (manual: <rst>=1 is valid only with <fun>=1, and
  // AT+QSIMDET takes effect after a reboot). Wait for RDY again. A
  // POWERED DOWN during this wait does not drop the UART or pulse PWRKEY.
  void armRebootWait();
  // Set the reboot flag without leaving WaitAt, so POWERED DOWN during
  // AT+CFUN=1,1 is a reboot and not a full power-off. Call before startAt.
  void expectReboot();

  bool startAt(const char* cmd, uint32_t timeoutMs);
  // Write exactly n bytes, then CR. Does not scan for a NUL past n.
  bool startAtN(const char* cmd, size_t n, uint32_t timeoutMs);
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
  // Same, but the length header is "<key> <n>" (for example "+QIRD:" for socket reads).
  bool startCaptureKey(const char* cmd, uint8_t* dest, uint16_t cap, uint32_t timeoutMs, const char* key);
  uint16_t captureLen() const { return _capGot; }
  bool captureActive() const { return _st == St::Capture; }
  // Drop unread UART bytes for up to ms (resync after a bad QFREAD frame).
  void drainFor(uint32_t ms);

  Status takeStatus();
  const char* response() const { return _rx; }

  // +QIURC / +QIOPEN / +CEREG lines seen while idle or during an AT command.
  // Direct-push bytes after a recv length are dropped, not stored as a line.
  // Returns true when dst got text. Clears the side buffer.
  bool takeIdleUrc(char* dst, size_t cap);

  // Count of +QIURC: "pdpdeact" lines seen (any state, wraps). Does not consume the idle buffer,
  // so the check-in loop still logs the URC. A lookup that started on a context compares it with
  // the count taken when the context came up: a change means the network dropped the context.
  uint16_t pdpDeactSeq() const { return _pdpDeactSeq; }
  // Give up on the AT command in flight now (result Timeout) instead of waiting out its timeout.
  // A late reply is ignored (Ready state); the next command clears the buffer first.
  void cancelAt();

  bool takeRiWake();
  void enableRiWake(bool on);
  static bool riPinConfigured();

  void uartBegin();
  void pinsQuiet();

private:
  enum class St : uint8_t {
    Off,
    Probe,  // UART up, AT sent, no PWRKEY yet
    OffGap, // hold PWRKEY low until 3 s after the last power-off, then on pulse
    PulseOn,
    WaitRdy,
    Settle,
    Ready,
    WaitAt,
    DrainData,
    PulseOff, // unused, kept for the state checks: recover is one pulse now
    Capture
  };

  enum class CapPh : uint8_t { Head, Body, Tail };

  St _st = St::Off;
  Status _status = Status::None;
  uint32_t _t0 = 0;
  uint32_t _deadline = 0;
  uint32_t _offMs = 0; // 0 = not powered off this boot; else millis at Off
  bool _readyUrc = false;
  bool _rebootWait = false;
  bool _repulsed = false; // WaitRdy saw POWERED DOWN and re-pulsed once this cycle
  bool _uartOn = false;
  bool _gnssOn = false;

  char _rx[1900];
  uint16_t _rxLen = 0;
  uint16_t _lineStart = 0;
  char _urc[24];
  // Idle cloud-message notes. Separate from _rx so the next AT can clear
  // the command buffer without losing a URC that arrived between commands.
  char _idle[480];
  uint16_t _idleN = 0;
  uint16_t _rawLeft = 0;
  uint16_t _pdpDeactSeq = 0;

  uint8_t* _capDst = nullptr;
  uint16_t _capCap = 0;
  uint16_t _capNeed = 0;
  uint16_t _capGot = 0;
  bool _capOverflow = false;
  CapPh _capPh = CapPh::Head;
  const char* _capKey = "CONNECT";
  char _capHead[160];
  uint16_t _capHeadN = 0;
  char _capTail[48];
  uint16_t _capTailN = 0;

  void clearRx();
  void beginPulse(uint32_t now);
  void noteIdleLine(const char* line);
  void consumeIdle();
  void feed();
  void feedCapture();
  void capByte(uint8_t c);
  void finishCapture(bool ok);
  void handleLine(const char* line);
  void finish(Status s);
};

#endif
