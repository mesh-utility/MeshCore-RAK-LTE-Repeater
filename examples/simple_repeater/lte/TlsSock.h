#pragma once

// TLS over a raw modem TCP socket (RAK LTE repeater).
//
// The BG77's own resolver (QIDNSGIP, and the lookups inside QHTTP / QSSLOPEN) can get stuck
// returning 565 while the data path works. This route does not use it:
//   1. AT+CGCONTRDP=1 gives the network DNS servers (network DNS only, nothing hard-coded).
//   2. A live DNS A query goes to those servers over a modem UDP socket (QIOPEN "UDP").
//   3. A modem TCP socket (QIOPEN "TCP") opens to that fresh address on port 443.
//   4. BearSSL on the nRF52 runs TLS 1.2 over that socket with the URL host as SNI and checks
//      the server certificate against the same public roots as CaBundle.h and the host name.
// No address is cached between requests.

#include <stddef.h>
#include <stdint.h>

// ---- Pure helpers (native tests: tools/rak-lte/test-tlssock.sh) ----

// DNS query for an A record. Returns the length or -1.
int tsDnsBuildQuery(uint8_t* out, size_t cap, const char* host, uint16_t id);
// First A record in a DNS reply with this id. ip gets dotted text. False on any problem.
bool tsDnsParseA(const uint8_t* msg, size_t n, uint16_t id, char* ip, size_t ipCap);
// Status code from "HTTP/1.x NNN". -1 if missing.
int tsHttpStatus(const char* resp, size_t n);
// 1 when the response is complete (headers plus Content-Length bytes, or the last chunk of a
// chunked body), 0 when more is needed or the end is the connection close.
int tsHttpComplete(const char* resp, size_t n);
// Decode a chunked body in place when Transfer-Encoding is chunked. Returns the new length.
size_t tsHttpDechunk(char* resp, size_t n);
// Offset of the body (after the blank line), or -1.
int tsHttpBodyOffset(const char* resp, size_t n);
// " HTTP/1.1" -> " HTTP/1.0" in the request line (so the server does not use chunked encoding).
void tsReqTo10(char* req, size_t len);
// Header value (case-insensitive name) copied into out. False if missing.
bool tsHttpHeader(const char* resp, size_t n, const char* name, char* out, size_t cap);

#if defined(ARDUINO) && defined(LTE_CHECKIN)
class BG77Modem;

struct TlsSockJob {
  // In
  char host[96];
  const char* req;    // full HTTP request (not printed: it can hold the device key)
  uint16_t reqLen;
  uint32_t epoch;     // current UTC seconds for certificate dates (0 = unknown -> fail)
  char* resp;         // response buffer, NUL-terminated on return
  uint16_t respCap;
  uint32_t limitMs;   // whole job limit
  // Optional: write a 200 body to this modem UFS file (name only, no "UFS:") instead of resp.
  // resp then holds only the status line and the few headers that matter.
  const char* ufsFile;
  // pdpdeact count (BG77Modem::pdpDeactSeq) when this context came up. A pdpdeact after that ends the DNS
  // lookup at once. Not valid (0): the count when the job starts.
  bool pdpSeqValid;
  uint16_t pdpSeq0;
  bool udpMode;       // true: single encrypted UDP datagram exchange on udpPort instead of TCP+TLS
  uint16_t udpPort;   // UDP destination port when udpMode=true (default 443)
  uint32_t udpRxTimeoutMs; // UDP reply wait timeout when udpMode=true (default 6000)
  bool allowRebuild;  // still no answer after the settle rounds (registration wait, lookup again): QIDEACT/QIACT once (no modem restart), then retry
  // Out
  volatile bool done;
  int status;         // HTTP status, or <= 0 on failure
  uint16_t respLen;
  uint32_t bodyLen;   // body bytes received (written to UFS in file mode)
  bool rebuilt;
  bool truncated;
  char why[48];       // short failure reason, no secrets
  char dns[20];       // DNS server that answered
  char ip[20];        // address used for this request (fresh lookup)
  uint32_t dnsMs, tcpMs, tlsMs, totalMs;
  int tlsErr;
};

// Starts the job on its own FreeRTOS task. The caller must not touch the modem until job->done.
bool tlsSockStart(BG77Modem* modem, TlsSockJob* job);
bool tlsSockActive();
#endif
