// Host C11 unit tests for OtaDelta.h / OtaDelta.c (exact firmware code).
#include "OtaDelta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  uint8_t* data;
  size_t len;
  size_t cap;
  bool failAfter;
  size_t limit;
} OutSink;

static bool sinkWrite(void* ctx, const uint8_t* data, size_t len) {
  OutSink* s = (OutSink*)ctx;
  if (s->failAfter && s->len + len > s->limit) return false;
  if (s->len + len > s->cap) {
    size_t ncap = s->cap ? s->cap * 2 : 65536;
    while (ncap < s->len + len) ncap *= 2;
    uint8_t* nb = (uint8_t*)realloc(s->data, ncap);
    if (!nb) return false;
    s->data = nb;
    s->cap = ncap;
  }
  memcpy(s->data + s->len, data, len);
  s->len += len;
  return true;
}

static uint8_t* readFile(const char* path, size_t* outLen) {
  FILE* f = fopen(path, "rb");
  if (!f) { fprintf(stderr, "FAIL open %s\n", path); exit(1); }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t* buf = (uint8_t*)malloc((size_t)sz + 1);
  if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    fprintf(stderr, "FAIL read %s\n", path); exit(1);
  }
  fclose(f);
  *outLen = (size_t)sz;
  return buf;
}

static int gFails = 0;

static void check(bool cond, const char* name, const char* detail) {
  if (cond) {
    printf("PASS %s\n", name);
  } else {
    printf("FAIL %s%s%s\n", name, detail ? ": " : "", detail ? detail : "");
    gFails++;
  }
}

static bool runDelta(const uint8_t* base, uint32_t baseSize, uint32_t targetSize,
                     const uint8_t* patch, size_t patchSize, size_t chunkSize,
                     OutSink* sink, const char** errOut) {
  static OtaDelta d;
  sink->len = 0;
  otaDeltaInit(&d, base, baseSize, targetSize, sinkWrite, sink);
  size_t off = 0;
  while (off < patchSize) {
    size_t n = patchSize - off;
    if (n > chunkSize) n = chunkSize;
    if (!otaDeltaFeed(&d, patch + off, n)) {
      if (errOut) *errOut = d.err;
      return false;
    }
    off += n;
  }
  if (!otaDeltaFinish(&d)) {
    if (errOut) *errOut = d.err;
    return false;
  }
  return true;
}

static uint8_t* makeRawPatch(uint32_t baseSize, uint32_t targetSize,
                             const uint8_t* ops, size_t opsLen, size_t* outLen) {
  uint8_t* p = (uint8_t*)calloc(1, 16 + opsLen);
  p[0] = 'R'; p[1] = 'K'; p[2] = 'D'; p[3] = '1';
  p[4] = 0;
  memcpy(p + 8, &baseSize, 4);
  memcpy(p + 12, &targetSize, 4);
  memcpy(p + 16, ops, opsLen);
  *outLen = 16 + opsLen;
  return p;
}

int main(int argc, char** argv) {
  printf("sizeof(OtaDelta) = %zu bytes\n", sizeof(OtaDelta));
  OutSink sink = {0};

  for (int i = 1; i + 2 < argc; i += 3) {
    size_t baseLen = 0, targetLen = 0, patchLen = 0;
    uint8_t* base = readFile(argv[i], &baseLen);
    uint8_t* target = readFile(argv[i + 1], &targetLen);
    uint8_t* patch = readFile(argv[i + 2], &patchLen);

    size_t chunks[3] = {512, 13, 1};
    for (int c = 0; c < 3; c++) {
      const char* err = NULL;
      sink.failAfter = false;
      bool ok = runDelta(base, (uint32_t)baseLen, (uint32_t)targetLen,
                         patch, patchLen, chunks[c], &sink, &err);
      bool match = ok && sink.len == targetLen && memcmp(sink.data, target, targetLen) == 0;
      char label[64];
      snprintf(label, sizeof(label), "real[%d] chunk=%zu (%zu B -> %zu B)", (i - 1) / 3, chunks[c], patchLen, targetLen);
      check(match, label, ok ? "byte mismatch" : err);
    }

    if (i == 1) {
      const char* err = NULL;
      // Corrupted payload byte
      uint8_t* bad = (uint8_t*)malloc(patchLen);
      memcpy(bad, patch, patchLen);
      bad[patchLen / 2] ^= 0x55;
      bool ok = runDelta(base, (uint32_t)baseLen, (uint32_t)targetLen, bad, patchLen, 512, &sink, &err);
      check(!ok || sink.len != targetLen || memcmp(sink.data, target, targetLen) != 0,
            "neg: corrupt payload byte rejected or differs", err);
      free(bad);

      // Truncated patch
      ok = runDelta(base, (uint32_t)baseLen, (uint32_t)targetLen, patch, patchLen - 10, 512, &sink, &err);
      check(!ok, "neg: truncated patch rejected", err);

      // Trailing byte
      uint8_t* trail = (uint8_t*)malloc(patchLen + 1);
      memcpy(trail, patch, patchLen);
      trail[patchLen] = 0x00;
      ok = runDelta(base, (uint32_t)baseLen, (uint32_t)targetLen, trail, patchLen + 1, 512, &sink, &err);
      check(!ok, "neg: trailing byte rejected", err);
      free(trail);

      // Wrong target size
      ok = runDelta(base, (uint32_t)baseLen, (uint32_t)targetLen - 4, patch, patchLen, 512, &sink, &err);
      check(!ok, "neg: wrong target_size rejected", err);

      // Wrong base content produces wrong output (caught by target SHA-256)
      uint8_t* wrongBase = (uint8_t*)malloc(baseLen);
      memcpy(wrongBase, base, baseLen);
      wrongBase[4096] ^= 0xFF;
      ok = runDelta(wrongBase, (uint32_t)baseLen, (uint32_t)targetLen, patch, patchLen, 512, &sink, &err);
      check(ok && (sink.len != targetLen || memcmp(sink.data, target, targetLen) != 0),
            "neg: wrong base produces different output (caught by sha256)", err);
      free(wrongBase);

      // Bad magic
      bad = (uint8_t*)malloc(patchLen);
      memcpy(bad, patch, patchLen);
      bad[0] = 'X';
      ok = runDelta(base, (uint32_t)baseLen, (uint32_t)targetLen, bad, patchLen, 512, &sink, &err);
      check(!ok, "neg: bad magic rejected", err);
      free(bad);

      // Output sink failure
      sink.failAfter = true;
      sink.limit = 2048;
      ok = runDelta(base, (uint32_t)baseLen, (uint32_t)targetLen, patch, patchLen, 512, &sink, &err);
      check(!ok, "neg: output sink failure aborts", err);
      sink.failAfter = false;
    }

    free(base);
    free(target);
    free(patch);
  }

  // Synthetic bounds tests
  uint8_t synthBase[8192];
  memset(synthBase, 0xAA, sizeof(synthBase));
  const char* err = NULL;
  size_t plen = 0;

  // Out-of-bounds positive seek: COPY len=100, seek=8150 (zigzag 16300 = 0xAC, 0x7F)
  {
    uint8_t ops[] = {0x00, 100, 0xAC, 0x7F, 0x03};
    uint8_t* p = makeRawPatch(8192, 8192, ops, sizeof(ops), &plen);
    check(!runDelta(synthBase, 8192, 8192, p, plen, 64, &sink, &err), "neg: COPY past base_size rejected", err);
    free(p);
  }
  // Negative base_pos seek: COPY len=10, seek=-1 (zigzag 1)
  {
    uint8_t ops[] = {0x00, 10, 0x01, 0x03};
    uint8_t* p = makeRawPatch(8192, 8192, ops, sizeof(ops), &plen);
    check(!runDelta(synthBase, 8192, 8192, p, plen, 64, &sink, &err), "neg: negative base_pos seek rejected", err);
    free(p);
  }
  // Unknown opcode
  {
    uint8_t ops[] = {0x77};
    uint8_t* p = makeRawPatch(8192, 8192, ops, sizeof(ops), &plen);
    check(!runDelta(synthBase, 8192, 8192, p, plen, 64, &sink, &err), "neg: unknown opcode rejected", err);
    free(p);
  }
  // Premature OP_END
  {
    uint8_t ops[] = {0x00, 10, 0x00, 0x03};
    uint8_t* p = makeRawPatch(8192, 8192, ops, sizeof(ops), &plen);
    check(!runDelta(synthBase, 8192, 8192, p, plen, 64, &sink, &err), "neg: premature OP_END rejected", err);
    free(p);
  }
  // Zero-length op
  {
    uint8_t ops[] = {0x00, 0x00, 0x00, 0x03};
    uint8_t* p = makeRawPatch(8192, 8192, ops, sizeof(ops), &plen);
    check(!runDelta(synthBase, 8192, 8192, p, plen, 64, &sink, &err), "neg: zero-length op rejected", err);
    free(p);
  }

  free(sink.data);
  printf("%s (%d failures)\n", gFails == 0 ? "ALL PASS" : "FAILED", gFails);
  return gFails == 0 ? 0 : 1;
}
