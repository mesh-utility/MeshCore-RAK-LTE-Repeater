#pragma once

// Streaming RKD1 binary delta applier for RAK4631 LTE OTA.
// Pure C11 (C/C++ compatible), zero dynamic allocation, no Arduino dependencies.
// Reads the base firmware directly from memory-mapped flash (const uint8_t* base)
// and streams reconstructed target bytes to an output callback in up to 1 KB chunks.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OTA_DELTA_MAX_IMAGE 0x000C7000u
#define OTA_DELTA_WIN_SIZE  4096u
#define OTA_DELTA_OUT_BUF   1024u

typedef bool (*OtaDeltaOutFn)(void* ctx, const uint8_t* data, size_t len);

typedef struct {
  uint16_t counts[16];
  uint16_t syms[288];
} OtaDeltaHuffLit;

typedef struct {
  uint16_t counts[16];
  uint16_t syms[32];
} OtaDeltaHuffDist;

typedef struct {
  uint16_t counts[16];
  uint16_t syms[19];
} OtaDeltaHuffCl;

typedef struct {
  uint8_t state;
  uint8_t bfinal;
  uint8_t btype;
  uint8_t bitcnt;
  uint32_t bitbuf;

  uint16_t h_code;
  uint16_t h_first;
  uint16_t h_index;
  uint8_t h_len;

  uint16_t stored_len;
  uint16_t stored_nlen;
  uint16_t hlit;
  uint16_t hdist;
  uint16_t hclen;
  uint16_t idx;
  uint16_t match_len;
  uint16_t match_dist;
  uint8_t extra_bits;
  uint8_t rep_val;

  OtaDeltaHuffLit lit;
  OtaDeltaHuffDist dist;
  OtaDeltaHuffCl cl;
  uint8_t lens[320];

  uint8_t win[OTA_DELTA_WIN_SIZE];
  uint16_t wpos;
  uint32_t wtotal;
  bool done;
} OtaDeltaInflate;

typedef struct {
  const uint8_t* base;
  uint32_t base_size;
  uint32_t target_size;
  OtaDeltaOutFn out_fn;
  void* out_ctx;

  uint8_t hdr[16];
  uint8_t hdr_n;
  uint8_t flags;

  uint8_t op_state;
  uint8_t cur_op;
  uint8_t var_shift;
  uint32_t var_val;
  uint32_t op_len;
  uint32_t base_pos;
  uint32_t out_pos;
  bool saw_end;
  bool failed;
  const char* err;

  uint8_t out_buf[OTA_DELTA_OUT_BUF];
  uint16_t out_buf_n;

  OtaDeltaInflate inf;
} OtaDelta;

void otaDeltaInit(OtaDelta* d, const uint8_t* base, uint32_t baseSize, uint32_t targetSize,
                  OtaDeltaOutFn outFn, void* outCtx);

bool otaDeltaFeed(OtaDelta* d, const uint8_t* data, size_t len);

bool otaDeltaFinish(OtaDelta* d);

#ifdef __cplusplus
}
#endif
