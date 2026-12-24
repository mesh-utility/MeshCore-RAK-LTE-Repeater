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
  
  // Regression test for v1 udpCiAddTagLongStr 2-byte length fix
  {
    uint8_t pt1[256];
    UdpCheckinEnc e1;
    udpCiBegin(&e1, pt1, sizeof(pt1), 100, 0, false);
    const char* jsn = "{\"temperature\":7.5}";
    assert(udpCiAddTagLongStr(&e1, UDP_TAG_SN, jsn, 200));
    int n1 = udpCiFinish(&e1);
    assert(n1 == 10 + 1 + 2 + (int)strlen(jsn));
    assert(pt1[10] == UDP_TAG_SN);
    assert(((pt1[11] << 8) | pt1[12]) == (int)strlen(jsn));
    assert(memcmp(pt1 + 13, jsn, strlen(jsn)) == 0);
  }

  // Protocol v2: full snapshot with 1-byte carrier + binary sensors + compact RSRP
  {
    const char* sensFull = "temperature=7.5 humidity=100 pressure=964.7 altitude=411 voltage=4.6 current=0.001 power=0.005 mcu_temperature=9.5";
    uint8_t pt2[256];
    UdpCheckinEnc e2;
    UdpSensorPrev sent[UDP_MAX_TRACKED_SENSORS];
    uint8_t sentN = 0;
    udpCiBeginV2(&e2, pt2, sizeof(pt2), 411145, 0, false, false);
    udpCiPutU16(&e2, 0, 398);
    udpCiPutU8(&e2, 1, 81);
    udpCiPutU16(&e2, 2, 395);
    udpCiPutU8(&e2, 3, 25);
    udpCiPutRsrpV2(&e2, -90);
    udpCiPutI8(&e2, 5, -14);
    udpCiPutU8(&e2, 6, 5);
    udpCiPutCarrierV2(&e2, "Verizon Wireless");
    assert(udpCiAddSensorsBin(&e2, sensFull, NULL, 0, sent, &sentN, true));
    int n2 = udpCiFinish(&e2);
    assert(n2 > 0 && sentN == 8);
    uint8_t d2[512];
    int dl2 = udpSealVer(key, UDP_VERSION_2, UDP_DIR_REQ, UDP_OP_CHECKIN, devId, epoch, ctr + 10, pt2, (size_t)n2, d2, sizeof(d2));
    assert(dl2 == n2 + UDP_OVERHEAD);
    UdpHeader h2;
    uint8_t out2[512];
    int ol2 = udpOpen(key, UDP_DIR_REQ, epoch, d2, (size_t)dl2, &h2, out2, sizeof(out2));
    assert(ol2 == n2 && h2.ver == UDP_VERSION_2 && h2.op == UDP_OP_CHECKIN);
    printf("v2_full_pt=%d v2_full_dgram=%d\n", n2, dl2);

    // Protocol v2 delta: only temperature (+0.3 C) and pressure (+0.6 hPa) moved beyond threshold
    const char* sensDelta = "temperature=7.8 humidity=100 pressure=965.3 altitude=411 voltage=4.61 current=0.001 power=0.005 mcu_temperature=9.5";
    uint8_t pt3[256];
    UdpCheckinEnc e3;
    UdpSensorPrev cand[UDP_MAX_TRACKED_SENSORS];
    uint8_t candN = 0;
    udpCiBeginV2(&e3, pt3, sizeof(pt3), 900, 0, false, true);
    udpCiPutRsrpV2(&e3, -92);
    assert(udpCiAddSensorsBin(&e3, sensDelta, sent, sentN, cand, &candN, false));
    int n3 = udpCiFinish(&e3);
    assert(n3 > 0 && candN == 8);
    printf("v2_delta_pt=%d v2_delta_dgram=%d\n", n3, n3 + UDP_OVERHEAD);

    // Carrier MCC-MNC fallback
    uint32_t mcc = 0;
    assert(udpCarrierId("Verizon Wireless", &mcc) == UDP_CARRIER_VERIZON);
    assert(udpCarrierId("T-Mobile", &mcc) == UDP_CARRIER_TMOBILE);
    assert(udpCarrierId("AT&T", &mcc) == UDP_CARRIER_ATT);
    assert(udpCarrierId("312-999", &mcc) == UDP_CARRIER_UNKNOWN_MCCMNC && mcc == 312999);

    // v2 compact reply with OTA seq
    uint8_t rEmpty[1] = { UDP_ST_OK };
    uint8_t rst = 99; uint32_t rseq = 99; int rcnt = 99;
    assert(udpParseRespV2(rEmpty, 1, &rst, &rseq, NULL, 0, &rcnt));
    assert(rst == UDP_ST_OK && rseq == 0 && rcnt == 0);
    uint8_t rOta[5] = { UDP_ST_OK | UDP_RESP_FLAG_OTA, 0x00, 0x00, 0x0F, 0x73 };
    assert(udpParseRespV2(rOta, 5, &rst, &rseq, NULL, 0, &rcnt));
    assert(rst == UDP_ST_OK && rseq == 3955 && rcnt == 0);
  }

  return 0;
}
