#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Parsed rak-lte OTA manifest. No Arduino types. The signed message is
// otaManifestCanonical(), not the raw file bytes.
struct OtaManifest {
  char board[40];
  char version[32];
  char build[24];
  uint32_t size;
  uint8_t sha256[32];
  char sha_hex[65];
  char url[200];
  uint8_t sig[64];
  bool have_sig;
};

// key=value lines, '#' comments, LF or CRLF. Unknown keys are ignored.
// sig=<128 hex> is optional. On failure *why is a short static token
// ("manifest", "board", "version", "build", "size", "sha", "url", "sig").
bool otaManifestParse(const char* text, size_t len, OtaManifest* out, const char** why);

// Exactly:
//   rak-lte-ota-v1\n
//   board=<board>\n
//   version=<version>\n
//   build=<build>\n
//   size=<decimal>\n
//   sha256=<64 lowercase hex>\n
//   url=<url>\n
// Returns the byte count, or 0 if it does not fit (out is then empty).
size_t otaManifestCanonical(const OtaManifest* m, char* out, size_t cap);

// have_sig and ed25519_verify over the canonical message. 1 from the library
// is success. pub is 32 bytes.
bool otaManifestVerify(const OtaManifest* m, const uint8_t pub[32]);

// Exactly 2*n hex digits, no prefix and no extra characters. A-F and a-f.
// n == 0 succeeds. On failure out is left unchanged.
bool otaHexToBytes(const char* hex, uint8_t* out, size_t n);

// "+QFUPL: <decimal>,<hex xor16>" with no 0x prefix. xor16 is base 16.
bool otaParseQfupl(const char* line, uint32_t* size, uint16_t* xor16);
