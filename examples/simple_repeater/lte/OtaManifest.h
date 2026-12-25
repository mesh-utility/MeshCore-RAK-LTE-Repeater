#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Largest manifest (bytes, excluding the NUL) this firmware accepts. Legacy firmware
// (v1.0.1 and earlier) rejects 1025 or more, so rolling rak-lte.manifest stays below 1025
// and multi-delta data lives in the separate rak-lte.v2.manifest.
#define OTA_MANIFEST_MAX_BYTES 2048
// Total delta entries a manifest may carry: the legacy delta_* block plus d2..d4.
#define OTA_DELTA_MAX 4

struct OtaDeltaEntry {
  bool present;    // all fields parsed and well formed, and d<n>_sig present
  uint8_t index;   // 2..OTA_DELTA_MAX, part of the signed message
  uint32_t from_size;
  uint8_t from_sha256[32];
  char from_sha_hex[65];
  uint32_t size;
  uint8_t sha256[32];
  char sha_hex[65];
  char loc[256];   // https URL or bare file name
  bool loc_is_url;
  uint8_t sig[64];
};

// Parsed rak-lte OTA manifest. No Arduino types. The signed message is
// otaManifestCanonical(), not the raw file bytes.
struct OtaManifest {
  char board[40];
  char version[32];
  char build[24];
  uint32_t size;
  uint8_t sha256[32];
  char sha_hex[65];
  char url[256];
  uint8_t sig[64];
  bool have_sig;
  bool have_seq;
  uint32_t seq;
  // Optional. When set, the lowercase 64-hex key is part of the signed message.
  // Applied as the pubkey override only when this manifest is flashed.
  bool have_next_pub;
  char next_pub[65];
  // Optional binary delta OTA metadata. Signed separately by delta_sig over
  // otaManifestDeltaCanonical() so older firmware (beta.5-beta.7) continues to
  // verify sig= over otaManifestCanonical() unchanged and download the full .bin.
  bool have_delta;
  uint32_t delta_from_size;
  uint8_t delta_from_sha256[32];
  char delta_from_sha_hex[65];
  uint32_t delta_size;
  uint8_t delta_sha256[32];
  char delta_sha_hex[65];
  char delta_url[256];
  uint8_t delta_sig[64];
  bool have_delta_sig;
  // Extra delta entries (multi-delta manifest, rak-lte.v2.manifest). Index n = 2..OTA_DELTA_MAX.
  // Keys: d<n>_from_size, d<n>_from_sha256, d<n>_size, d<n>_sha256, d<n>_url, d<n>_sig.
  // d<n>_url is either a full https URL or a bare file name resolved next to the manifest.
  // Each is signed separately by d<n>_sig over otaManifestExtraDeltaCanonical().
  uint8_t extra_count;  // OTA_DELTA_MAX - 1
  OtaDeltaEntry extra[OTA_DELTA_MAX - 1];
};

// seq against the running image's FW_OTA_SEQ.
enum OtaSeqKind : uint8_t {
  OTA_SEQ_NEWER = 0,  // seq > running: may be offered
  OTA_SEQ_SAME,       // seq == running: up to date
  OTA_SEQ_OLDER,      // seq < running: downgrade
  OTA_SEQ_ABSENT      // no seq field
};

OtaSeqKind otaSeqClassify(bool haveSeq, uint32_t seq, uint32_t running);

// automatic (auto-update) applies only a newer seq.
// force (USB serial or authenticated mesh admin on 'lte update start force')
// also allows a missing or older seq. Same seq is never an apply.
bool otaSeqAllowsApply(OtaSeqKind kind, bool force, bool automatic);

// key=value lines, '#' comments, LF or CRLF. Unknown keys are ignored.
// sig=<128 hex> is optional. On failure *why is a short static token
// ("manifest", "board", "version", "build", "size", "sha", "url", "sig").
// Malformed optional delta_* fields clear have_delta without rejecting the
// full-image manifest.
bool otaManifestParse(const char* text, size_t len, OtaManifest* out, const char** why);

// Exactly:
//   rak-lte-ota-v1\n
//   board=<board>\n
//   version=<version>\n
//   build=<build>\n
//   size=<decimal>\n
//   sha256=<64 lowercase hex>\n
//   url=<url>\n
//   seq=<decimal>\n       only when have_seq is set
//   next_pub=<64 hex>\n   only when have_next_pub is set, after seq
// Returns the byte count, or 0 if it does not fit (out is then empty).
// A manifest with no seq and no next_pub signs the same bytes as before those
// fields existed. seq still comes before next_pub when both are present.
size_t otaManifestCanonical(const OtaManifest* m, char* out, size_t cap);

// Canonical message signed by delta_sig:
//   rak-lte-ota-delta-v1\n
//   board=<board>\n
//   version=<version>\n
//   build=<build>\n
//   size=<decimal>\n
//   sha256=<64 lowercase hex>\n
//   seq=<decimal>\n       only when have_seq is set
//   delta_from_size=<decimal>\n
//   delta_from_sha256=<64 lowercase hex>\n
//   delta_size=<decimal>\n
//   delta_sha256=<64 lowercase hex>\n
//   delta_url=<delta_url>\n
size_t otaManifestDeltaCanonical(const OtaManifest* m, char* out, size_t cap);

// have_sig and ed25519_verify over the canonical message. 1 from the library
// is success. pub is 32 bytes.
bool otaManifestVerify(const OtaManifest* m, const uint8_t pub[32]);

// have_delta && have_delta_sig and ed25519_verify over otaManifestDeltaCanonical().
bool otaManifestDeltaVerify(const OtaManifest* m, const uint8_t pub[32]);

// Exactly 2*n hex digits, no prefix and no extra characters. A-F and a-f.
// n == 0 succeeds. On failure out is left unchanged.
bool otaHexToBytes(const char* hex, uint8_t* out, size_t n);

// "+QFUPL: <decimal>,<hex xor16>" with no 0x prefix. xor16 is base 16.
bool otaParseQfupl(const char* line, uint32_t* size, uint16_t* xor16);

// Canonical message signed by d<n>_sig (e->index == n):
//   rak-lte-ota-delta-v2
//   board, version, build, size, sha256 (same lines as rak-lte-ota-delta-v1)
//   seq=<decimal>        only when have_seq is set
//   index=<n>
//   delta_from_size, delta_from_sha256, delta_size, delta_sha256
//   delta_url=<loc>      exactly as written (URL or file name)
size_t otaManifestExtraDeltaCanonical(const OtaManifest* m, const OtaDeltaEntry* e, char* out, size_t cap);

// e->present and ed25519_verify over otaManifestExtraDeltaCanonical().
bool otaManifestExtraDeltaVerify(const OtaManifest* m, const OtaDeltaEntry* e, const uint8_t pub[32]);

// Builds the multi-delta manifest URL for a legacy manifest URL: when url ends in
// "/rak-lte.manifest" writes the same URL ending in "/rak-lte.v2.manifest" and returns true.
// Returns false (out emptied) for any other URL or when it does not fit.
bool otaManifestV2Url(const char* url, char* out, size_t cap);

// Resolves an extra entry locator against the manifest URL that was requested.
// Full https URLs are copied. A bare file name replaces the last path segment of
// manifestUrl. Returns false when the result is not a valid https URL.
bool otaDeltaResolveLoc(const char* manifestUrl, const OtaDeltaEntry* e, char* out, size_t cap);
