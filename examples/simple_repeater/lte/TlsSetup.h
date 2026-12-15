#pragma once

// BG77 TLS setup. Pure: builds AT commands and judges clock text.
// No Arduino. The PEM itself lives in CaBundle.h and is pulled in by the .cpp.

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define TLS_SSL_CTX 1
#define TLS_TIME_MIN_YEAR 2025
#define TLS_CA_UFS_NAME "cacert.pem"

// Happy-path commands before an HTTPS request when verification is on.
// Does not include the conditional CA upload or the CCLK fallback.
// Order is fixed:
//   AT+CTZU=1
//   AT+QLTS=2
//   AT+QSSLCFG="sslversion",<ctx>,4
//   AT+QSSLCFG="ciphersuite",<ctx>,0xFFFF
//   AT+QSSLCFG="seclevel",<ctx>,1
//   AT+QSSLCFG="cacert",<ctx>,"UFS:cacert.pem"
//   AT+QSSLCFG="ignorelocaltime",<ctx>,0
//   AT+QSSLCFG="sni",<ctx>,1
// Each command is written to out[i * rowCap]. Returns the count, or 0.
int tlsVerifyHappyCommands(int ctx, char* out, int rows, int rowCap);

// QSSLCFG lines only. verify false is seclevel 0, no cacert, ignorelocaltime 1.
int tlsSslCommands(bool verify, int ctx, char* out, int rows, int rowCap);

// Year from +QLTS: "YYYY/MM/DD,..." or +CCLK: "YY/MM/DD,...".
// Two-digit years are 2000+yy. Returns false if no date is present.
bool tlsParseYear(const char* resp, int* year);
bool tlsYearOk(int year);

// Quectel +QFUPL checksum: XOR of big-endian 16-bit words.
// An odd trailing byte is XOR'd in the high position.
uint16_t tlsXor16(const uint8_t* data, size_t n);

const char* tlsCaPem();
size_t tlsCaLen();
uint16_t tlsCaXor();
bool tlsCaMatches(uint32_t storedSize, uint16_t storedXor);

// +QFLST: "UFS:cacert.pem",<size>  (size is the last comma-separated field).
bool tlsParseQflstSize(const char* resp, uint32_t* size);

// AT+QFUPL="UFS:cacert.pem",<len>,60
bool tlsCaUploadCmd(char* out, size_t cap, uint32_t len);

// AT+CCLK="yy/MM/dd,hh:mm:ss+00" for a UTC epoch in 2025..2099. False otherwise.
bool tlsCclkSetCmd(char* out, size_t cap, uint32_t epoch);

enum TlsSend : uint8_t { TLS_SEND_AT = 0, TLS_SEND_PEM = 1, TLS_SEND_DONE = 2 };

enum TlsRes : uint8_t { TLS_RES_OK = 0, TLS_RES_CONNECT = 1, TLS_RES_ERR = 2 };

// Stepper the firmware runs after the PDP context has an address.
// verify false skips the clock and the CA file and programs seclevel 0.
// cfgMatch is true when /lte.cfg already records this bundle's length and xor16.
// A QFLST size match plus cfgMatch skips the upload.
// A good first QLTS or CCLK skips the rescue. If both years are under 2025:
// a mesh epoch (tlsDriveSetMeshEpoch) is written with AT+CCLK and re-read;
// otherwise AT+QNTP runs, then QLTS/CCLK are read again. Only then "tls: no valid time".
// urc and at_ms describe the command tlsDriveNext just built (empty urc = plain AT).
struct TlsDrive {
  uint8_t ph;
  uint8_t ssl_i;
  uint8_t ssl_n;
  uint8_t time_tries;
  bool verify;
  bool cfg_match;
  bool clock_only;
  bool did_upload;
  bool failed;
  int wait_ms;
  TlsSend send;
  char err[40];
  char cmd[96];
  uint32_t mesh_epoch;
  int at_ms;
  char urc[12];
};

void tlsDriveInit(TlsDrive* d, bool verify, bool cfgMatch);
// Clock check only (CTZU, QLTS, CCLK, mesh-clock or NTP rescue), then done: no CA file upload and no
// QSSLCFG. Call right after tlsDriveInit. The check-in uses this because TLS runs on the nRF52 and
// the modem's own SSL stack is not used. verify false still skips the clock check.
void tlsDriveClockOnly(TlsDrive* d);
// Stores epoch only when tlsCclkSetCmd accepts it. Otherwise mesh_epoch stays 0
// and the drive uses NTP instead of a modem clock write.
void tlsDriveSetMeshEpoch(TlsDrive* d, uint32_t epoch);
// Fills send/cmd. False when failed or done (check failed and send).
bool tlsDriveNext(TlsDrive* d);
// Feed the modem result of the command tlsDriveNext just produced.
bool tlsDriveResult(TlsDrive* d, TlsRes res, const char* resp);
