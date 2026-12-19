#pragma once

// MeshCore Binary UDP Protocol v1 (see oci-udp-bridge/PROTOCOL.md).
// Valid C99 and C++11 + BearSSL (no Arduino/FreeRTOS dependencies) so it can be
// host-tested natively with gcc against the Go bridge and TypeScript portal test vectors.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UDP_MAGIC           0xD4
#define UDP_VERSION         1
#define UDP_HEADER_LEN      12
#define UDP_TAG_LEN         16
#define UDP_OVERHEAD        (UDP_HEADER_LEN + UDP_TAG_LEN)
#define UDP_MAX_DGRAM       512

#define UDP_DIR_REQ         0x01
#define UDP_DIR_RESP        0x02

#define UDP_OP_PING         0x1
#define UDP_OP_CHECKIN      0x2
#define UDP_OP_CMDACK       0x3
#define UDP_OP_PONG         0x9
#define UDP_OP_CHECKIN_RESP 0xA
#define UDP_OP_ACK_RESP     0xB
#define UDP_OP_ERROR        0xF

#define UDP_ST_OK           0
#define UDP_ST_GONE         1
#define UDP_ST_AUTH         2
#define UDP_ST_UPSTREAM     3
#define UDP_ST_BAD_BODY     4

#define UDP_TAG_IP          1
#define UDP_TAG_IC          2
#define UDP_TAG_OT          3
#define UDP_TAG_DN          4
#define UDP_TAG_PN          5
#define UDP_TAG_LQ          6
#define UDP_TAG_SN          7
#define UDP_TAG_MSG         8

typedef struct {
  uint8_t  op;
  char     dev[11];     // 10-char NUL-terminated portal device id
  uint8_t  devBin[7];
  uint32_t ctr;         // 24-bit
} UdpHeader;

typedef struct {
  char id[28];
  char text[160];
} UdpCmdItem;

typedef struct {
  uint8_t* buf;
  size_t   cap;
  size_t   len;
  uint32_t present;
  bool     overflow;
} UdpCheckinEnc;

// K = HMAC-SHA256(key = token_ascii, msg = "meshcore-udp-bridge-v1")[0:16]
void udpDeriveKey(const char* token, size_t tokenLen, uint8_t outKey[16]);

// Pack/unpack 10-char portal device id ([a-z][a-z2-7]{9}) <-> 7 bytes.
bool udpPackId(const char* id, uint8_t out[7]);
bool udpUnpackId(const uint8_t in[7], char out[11]);

static inline uint16_t udpEpoch(uint32_t unixSec) {
  return (uint16_t)(unixSec / 86400UL + 1UL);
}

// 12-byte GCM nonce: dir(1) || epoch_be(2) || ctr24_be(3) || devBin[1..6](6)
void udpNonce(uint8_t dir, uint16_t epoch, const uint8_t devBin[7], uint32_t ctr, uint8_t out[12]);

// Seal plaintext into a complete datagram. Returns total length (28 + ptLen) or -1.
int udpSeal(const uint8_t key[16], uint8_t dir, uint8_t op, const char* devId,
            uint16_t epoch, uint32_t ctr, const uint8_t* pt, size_t ptLen,
            uint8_t* out, size_t outCap);

// Authenticate and decrypt datagram. Returns plaintext length (>= 0) or -1.
int udpOpen(const uint8_t key[16], uint8_t dir, uint16_t epoch,
            const uint8_t* pkt, size_t pktLen, UdpHeader* hdrOut,
            uint8_t* ptOut, size_t ptCap);

// Parse PONG plaintext (status u8, server_unix u32).
bool udpParsePong(const uint8_t* pt, size_t ptLen, uint8_t* statusOut, uint32_t* serverUnixOut);

// Parse CHECKIN_RESP / ACK_RESP plaintext (status u8, n u8, n*(id, text)) or ERROR (status u8).
bool udpParseResp(const uint8_t* pt, size_t ptLen, uint8_t* statusOut,
                  UdpCmdItem* cmds, int maxCmds, int* cmdCountOut);

// Build CMDACK plaintext. Returns length or -1.
int udpBuildCmdAck(const char* id, const char* cmd, const char* output, const char* err,
                   uint8_t* out, size_t cap, bool dryRun);

// CHECKIN encoder helpers (fields must be added in strictly increasing bit order 0..31).
void udpCiBegin(UdpCheckinEnc* e, uint8_t* dst, size_t dstCap, uint32_t uptimeS, uint8_t wake, bool dryRun);
bool udpCiPutU8(UdpCheckinEnc* e, uint8_t bit, uint8_t v);
bool udpCiPutI8(UdpCheckinEnc* e, uint8_t bit, int8_t v);
bool udpCiPutU16(UdpCheckinEnc* e, uint8_t bit, uint16_t v);
bool udpCiPutI16(UdpCheckinEnc* e, uint8_t bit, int16_t v);
bool udpCiPutU32(UdpCheckinEnc* e, uint8_t bit, uint32_t v);
bool udpCiPutStr(UdpCheckinEnc* e, uint8_t bit, const char* s, size_t maxLen);
bool udpCiPutCoord(UdpCheckinEnc* e, uint8_t bit, double deg);
bool udpCiAddTagStr(UdpCheckinEnc* e, uint8_t tag, const char* s, size_t maxLen);
bool udpCiAddTagU16(UdpCheckinEnc* e, uint8_t tag, uint16_t v);
bool udpCiAddTagLongStr(UdpCheckinEnc* e, uint8_t tag, const char* s, size_t maxLen);
int  udpCiFinish(UdpCheckinEnc* e);

#ifdef __cplusplus
}
#endif
