#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "UdpProto.h"

static void printHex(const char* label, const uint8_t* b, size_t n) {
  printf("%s=", label);
  for (size_t i = 0; i < n; i++) printf("%02x", b[i]);
  printf("\n");
}

int main(void) {
  const char* devId = "ab23456723";
  const char* token = "abcdefghijklmnopqrstuvwxyz0123456789ABCDEFG";
  uint16_t epoch = udpEpoch(1797700000UL);
  uint32_t ctr = 42;

  uint8_t key[16];
  udpDeriveKey(token, strlen(token), key);
  printHex("key", key, 16);

  uint8_t devBin[7];
  assert(udpPackId(devId, devBin));
  char unpacked[11];
  assert(udpUnpackId(devBin, unpacked));
  assert(strcmp(unpacked, devId) == 0);
  printHex("devBin", devBin, 7);

  uint8_t nonce[12];
  udpNonce(UDP_DIR_REQ, epoch, devBin, ctr, nonce);
  printHex("nonce", nonce, 12);

  uint8_t pt[484];
  UdpCheckinEnc enc;
  udpCiBegin(&enc, pt, sizeof(pt), 3600, 0, false);
  udpCiPutU16(&enc, 0, 415);      // bv = 4.15
  udpCiPutU8(&enc, 1, 95);        // bp = 95
  udpCiPutU8(&enc, 3, 20);        // c = 20
  udpCiPutI16(&enc, 4, -95);      // rp = -95
  udpCiPutI8(&enc, 5, -10);       // rq = -10
  udpCiPutU8(&enc, 6, 5);         // r = 5
  udpCiPutU32(&enc, 19, 12);      // ag = 12
  udpCiPutU16(&enc, 20, 0);       // sf = 0
  int ptLen = udpCiFinish(&enc);
  assert(ptLen > 0);
  printHex("checkin_pt", pt, (size_t)ptLen);

  uint8_t dgram[512];
  int dLen = udpSeal(key, UDP_DIR_REQ, UDP_OP_CHECKIN, devId, epoch, ctr, pt, (size_t)ptLen, dgram, sizeof(dgram));
  assert(dLen == ptLen + UDP_OVERHEAD);
  printHex("checkin_dgram", dgram, (size_t)dLen);

  // Verify self-open and tamper detection
  UdpHeader hdr;
  uint8_t outPt[484];
  int oLen = udpOpen(key, UDP_DIR_REQ, epoch, dgram, (size_t)dLen, &hdr, outPt, sizeof(outPt));
  assert(oLen == ptLen);
  assert(memcmp(outPt, pt, (size_t)ptLen) == 0);
  assert(hdr.op == UDP_OP_CHECKIN && hdr.ctr == ctr && strcmp(hdr.dev, devId) == 0);

  dgram[dLen - 1] ^= 0x01;
  assert(udpOpen(key, UDP_DIR_REQ, epoch, dgram, (size_t)dLen, &hdr, outPt, sizeof(outPt)) == -1);
  dgram[dLen - 1] ^= 0x01;

  // Build CMDACK plaintext
  uint8_t ackPt[484];
  int aLen = udpBuildCmdAck("cmd123456789a", "cli lte status", "ok rsrp=-95", "", ackPt, sizeof(ackPt), false);
  assert(aLen > 0);
  int adLen = udpSeal(key, UDP_DIR_REQ, UDP_OP_CMDACK, devId, epoch, ctr + 1, ackPt, (size_t)aLen, dgram, sizeof(dgram));
  assert(adLen == aLen + UDP_OVERHEAD);
  printHex("cmdack_dgram", dgram, (size_t)adLen);

  printf("epoch=%u\n", (unsigned)epoch);
  printf("C_BEARSSL_OK=1\n");
  return 0;
}
