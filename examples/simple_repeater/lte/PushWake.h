#pragma once

// Cloud-message decisions for a BG77 UDP SERVICE listener. No Arduino types.
// URC text matches the BG95&BG77&BG600L TCP/IP application note:
//   +QIURC: "recv",<connectID>                         buffer access mode
//   +QIURC: "recv",<connectID>,<len>[,<remoteIP>,<remote_port>]  direct push
//   +QIURC: "closed",<connectID>
//   +QIURC: "pdpdeact",<contextID>
//   +QIOPEN: <connectID>,<err>     err 0 means the socket opened
//
// Beta.1 keeps the modem awake and registered, so this listener does not
// enable eDRX, AT+QSCLK, RI-pin wake, or DTR sleep. lte.push only means
// "listen on the UDP port while registered". Default is on: the modem is
// already up, so the listen adds no extra idle current.

#include <stddef.h>
#include <stdint.h>

enum : uint32_t {
  PUSH_MIN_GAP_MS = 15000,
  PUSH_HOUR_MS = 3600000u,
  PUSH_MAX_PER_HOUR = 30
};

enum : uint16_t { PUSH_PORT_DEFAULT = 4010, PUSH_PORT_MIN = 1024, PUSH_PORT_MAX = 65535 };

enum : int { PUSH_CONN_ID = 11 };

struct PushLimit {
  uint32_t lastMs;
  uint32_t windowStartMs;
  uint16_t count;
  uint8_t haveLast;
};

// 1 = run a check-in. 0 = drop this wake (too soon, or the hour cap).
// Only an admitted wake moves lastMs and the hour count.
int pushAdmit(PushLimit* s, uint32_t nowMs, uint32_t minGapMs, uint16_t perHour);

struct PushUrcScan {
  int recv;
  int recvLen; // -1 when the URC has no length (buffer mode)
  int closed;
  int pdp;
  int opened;
  int openId;
  int openErr; // -1 when no +QIOPEN line
};

void pushUrcInit(PushUrcScan* s);

// connId is the UDP SERVICE socket (11). closed/recv match that id.
// pdpdeact matches any context. openErr is for that connect id.
void pushScanUrc(const char* text, int connId, PushUrcScan* s);

// Flags from one scan. wake is 1 when a recv for the listener was seen.
// The caller applies the rate limit. reopen is closed, pdpdeact, or a
// non-zero +QIOPEN err. up is +QIOPEN with err 0.
struct PushDecide {
  int wake;
  int reopen;
  int up;
  int recvLen;
};

void pushDecide(const PushUrcScan* s, PushDecide* out);

// 1 when a recv has no inline length, so the payload is still in the socket.
int pushNeedsQird(const PushUrcScan* s);

// Last +CEREG stat in the text. Query form is +CEREG: <n>,<stat>.
// The URC form is +CEREG: <stat>. Returns 1 when a stat was found.
int pushCeregStat(const char* text, int* stat);

// AT+QIOPEN=1,11,"UDP SERVICE","127.0.0.1",0,<port>,1
// AT+QICLOSE=11
// AT+QIRD=11,1500
// Returns length, or -1 if it does not fit. Port outside 1024..65535 uses 4010.
int pushOpenCmd(char* dst, size_t cap, unsigned port);
int pushCloseCmd(char* dst, size_t cap);
int pushQirdCmd(char* dst, size_t cap);

// "udp:<port>,up" when the listener is open, otherwise "off".
// Returns length, or -1 if it does not fit.
int pushStatusField(char* dst, size_t cap, int listenerUp, unsigned port);

// Append " push=<field>" when it fits. cap includes the NUL.
// Returns the new length, or the old length when it does not fit.
int pushStatusAppend(char* dst, size_t cap, int listenerUp, unsigned port);

// What a check-in does about the listener before it reports it.
// The check-in itself drops the data context (AT+QIDEACT at its start, and
// once more on a context rebuild), which closes the UDP socket. The session
// opens it again before the status and command replies are built, so the
// reported state is the state the repeater idles in.
//   NONE        nothing to do: push off, already up, not registered, or the
//               open was already tried PUSH_SESSION_TRIES times this session
//   OPEN        AT+QIOPEN
//   CLOSE_OPEN  AT+QICLOSE first (the id may be half open), then AT+QIOPEN
// A listener that still does not open stays reported as off.
enum : int { PUSH_PLAN_NONE = 0, PUSH_PLAN_OPEN = 1, PUSH_PLAN_CLOSE_OPEN = 2 };
enum : int { PUSH_SESSION_TRIES = 2 };
int pushSessionPlan(int on, int up, int closeFirst, int registered, int tries);

// on|off. False on anything else.
bool pushParseOn(const char* text, int* on);

// 1024..65535. False otherwise.
bool pushParsePort(const char* text, uint16_t* port);

// Direct-push byte count after a +QIURC "recv" line.
// -1 when the line is not that URC. 0 when it names no length (buffer mode).
int pushRecvDataLen(const char* line);
