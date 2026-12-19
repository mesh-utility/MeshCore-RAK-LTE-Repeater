#include "OtaDelta.h"

#include <string.h>

#define FLAG_DEFLATE12 0x01u

#define OP_COPY   0x00u
#define OP_ADD    0x01u
#define OP_INSERT 0x02u
#define OP_END    0x03u

enum {
  OP_ST_TAG = 0,
  OP_ST_LEN,
  OP_ST_SEEK,
  OP_ST_ADD_DATA,
  OP_ST_INS_DATA,
  OP_ST_END,
};

enum {
  INF_BLK_HDR = 0,
  INF_STORED_LEN,
  INF_STORED_NLEN,
  INF_STORED_DATA,
  INF_DYN_HDR,
  INF_DYN_CL_LENS,
  INF_DYN_LENS_SYM,
  INF_DYN_LENS_EXTRA,
  INF_LIT_SYM,
  INF_LEN_EXTRA,
  INF_DIST_SYM,
  INF_DIST_EXTRA,
  INF_DONE,
};

static const uint8_t kClOrder[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15,
};

static const uint16_t kLenBase[29] = {
    3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258,
};

static const uint8_t kLenExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
    2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
};

static const uint16_t kDistBase[30] = {
    1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
    33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577,
};

static const uint8_t kDistExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
};

static bool deltaFail(OtaDelta* d, const char* msg) {
  if (!d->failed) {
    d->failed = true;
    d->err = msg;
  }
  return false;
}

static uint32_t readU32LE(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool flushOut(OtaDelta* d) {
  if (d->out_buf_n == 0) return true;
  if (!d->out_fn || !d->out_fn(d->out_ctx, d->out_buf, d->out_buf_n)) {
    return deltaFail(d, "delta write");
  }
  d->out_buf_n = 0;
  return true;
}

static bool emitByte(OtaDelta* d, uint8_t b) {
  d->out_buf[d->out_buf_n++] = b;
  d->out_pos++;
  if (d->out_buf_n >= OTA_DELTA_OUT_BUF) {
    return flushOut(d);
  }
  return true;
}

static bool emitSlice(OtaDelta* d, const uint8_t* p, uint32_t n) {
  while (n > 0) {
    uint32_t room = (uint32_t)(OTA_DELTA_OUT_BUF - d->out_buf_n);
    uint32_t take = (n < room) ? n : room;
    memcpy(d->out_buf + d->out_buf_n, p, take);
    d->out_buf_n = (uint16_t)(d->out_buf_n + take);
    d->out_pos += take;
    p += take;
    n -= take;
    if (d->out_buf_n >= OTA_DELTA_OUT_BUF) {
      if (!flushOut(d)) return false;
    }
  }
  return true;
}

static bool applySeekAndBounds(OtaDelta* d, int32_t seek) {
  int64_t nextBase = (int64_t)d->base_pos + (int64_t)seek;
  if (nextBase < 0 || nextBase > (int64_t)d->base_size) {
    return deltaFail(d, "delta seek");
  }
  if (d->op_len == 0 || (int64_t)d->op_len > (int64_t)d->base_size - nextBase) {
    return deltaFail(d, "delta bounds");
  }
  if (d->op_len > d->target_size - d->out_pos) {
    return deltaFail(d, "delta size");
  }
  d->base_pos = (uint32_t)nextBase;
  return true;
}

static bool feedOpByte(OtaDelta* d, uint8_t b) {
  if (d->failed) return false;
  switch (d->op_state) {
    case OP_ST_TAG:
      if (b == OP_END) {
        if (d->out_pos != d->target_size) return deltaFail(d, "delta short");
        d->saw_end = true;
        d->op_state = OP_ST_END;
        return true;
      }
      if (b != OP_COPY && b != OP_ADD && b != OP_INSERT) {
        return deltaFail(d, "delta op");
      }
      d->cur_op = b;
      d->var_val = 0;
      d->var_shift = 0;
      d->op_state = OP_ST_LEN;
      return true;

    case OP_ST_LEN:
      if (d->var_shift >= 35u || (d->var_shift == 28u && (b & 0xF0u) != 0)) {
        return deltaFail(d, "delta varint");
      }
      d->var_val |= (uint32_t)(b & 0x7Fu) << d->var_shift;
      d->var_shift = (uint8_t)(d->var_shift + 7u);
      if (b & 0x80u) return true;
      d->op_len = d->var_val;
      if (d->op_len == 0 || d->op_len > d->target_size - d->out_pos) {
        return deltaFail(d, "delta len");
      }
      if (d->cur_op == OP_INSERT) {
        d->op_state = OP_ST_INS_DATA;
      } else {
        d->var_val = 0;
        d->var_shift = 0;
        d->op_state = OP_ST_SEEK;
      }
      return true;

    case OP_ST_SEEK: {
      if (d->var_shift >= 35u || (d->var_shift == 28u && (b & 0xF0u) != 0)) {
        return deltaFail(d, "delta varint");
      }
      d->var_val |= (uint32_t)(b & 0x7Fu) << d->var_shift;
      d->var_shift = (uint8_t)(d->var_shift + 7u);
      if (b & 0x80u) return true;
      uint32_t z = d->var_val;
      int32_t seek = (int32_t)((z >> 1) ^ (uint32_t)(-(int32_t)(z & 1u)));
      if (!applySeekAndBounds(d, seek)) return false;
      if (d->cur_op == OP_COPY) {
        if (!emitSlice(d, d->base + d->base_pos, d->op_len)) return false;
        d->base_pos += d->op_len;
        d->op_len = 0;
        d->op_state = OP_ST_TAG;
      } else {
        d->op_state = OP_ST_ADD_DATA;
      }
      return true;
    }

    case OP_ST_ADD_DATA: {
      uint8_t v = (uint8_t)(d->base[d->base_pos++] + b);
      if (!emitByte(d, v)) return false;
      if (--d->op_len == 0) {
        d->op_state = OP_ST_TAG;
      }
      return true;
    }

    case OP_ST_INS_DATA:
      if (!emitByte(d, b)) return false;
      if (--d->op_len == 0) {
        d->op_state = OP_ST_TAG;
      }
      return true;

    case OP_ST_END:
      return deltaFail(d, "delta trail");
  }
  return deltaFail(d, "delta state");
}

// ---- Streaming RFC 1951 raw deflate (4 KB sliding window) ----

static bool huffBuild(uint16_t counts[16], uint16_t* syms, const uint8_t* lens, uint16_t numSyms) {
  memset(counts, 0, 16 * sizeof(uint16_t));
  for (uint16_t i = 0; i < numSyms; i++) {
    if (lens[i] > 15) return false;
    counts[lens[i]]++;
  }
  counts[0] = 0;
  int32_t left = 1;
  for (int len = 1; len <= 15; len++) {
    left <<= 1;
    left -= (int32_t)counts[len];
    if (left < 0) return false;
  }
  uint16_t offs[16];
  offs[1] = 0;
  for (int len = 1; len < 15; len++) {
    offs[len + 1] = (uint16_t)(offs[len] + counts[len]);
  }
  for (uint16_t sym = 0; sym < numSyms; sym++) {
    uint8_t l = lens[sym];
    if (l != 0) {
      syms[offs[l]++] = sym;
    }
  }
  return true;
}

static void huffBuildFixed(OtaDeltaInflate* inf) {
  for (uint16_t i = 0; i <= 143; i++) inf->lens[i] = 8;
  for (uint16_t i = 144; i <= 255; i++) inf->lens[i] = 9;
  for (uint16_t i = 256; i <= 279; i++) inf->lens[i] = 7;
  for (uint16_t i = 280; i <= 287; i++) inf->lens[i] = 8;
  huffBuild(inf->lit.counts, inf->lit.syms, inf->lens, 288);
  for (uint16_t i = 0; i < 32; i++) inf->lens[i] = 5;
  huffBuild(inf->dist.counts, inf->dist.syms, inf->lens, 32);
}

static void huffResetStep(OtaDeltaInflate* inf) {
  inf->h_code = 0;
  inf->h_first = 0;
  inf->h_index = 0;
  inf->h_len = 0;
}

static bool infNeedBits(OtaDeltaInflate* inf, uint8_t n, const uint8_t** in, size_t* inLen) {
  while (inf->bitcnt < n) {
    if (*inLen == 0) return false;
    inf->bitbuf |= (uint32_t)(*(*in)++) << inf->bitcnt;
    inf->bitcnt = (uint8_t)(inf->bitcnt + 8u);
    (*inLen)--;
  }
  return true;
}

static uint32_t infTakeBits(OtaDeltaInflate* inf, uint8_t n) {
  uint32_t v = inf->bitbuf & ((1u << n) - 1u);
  inf->bitbuf >>= n;
  inf->bitcnt = (uint8_t)(inf->bitcnt - n);
  return v;
}

static int infDecodeHuff(OtaDeltaInflate* inf, const uint16_t counts[16], const uint16_t* syms,
                         const uint8_t** in, size_t* inLen, uint16_t* symOut) {
  for (;;) {
    if (!infNeedBits(inf, 1, in, inLen)) return 0;
    uint16_t bit = (uint16_t)infTakeBits(inf, 1);
    inf->h_code = (uint16_t)((inf->h_code << 1) | bit);
    inf->h_len++;
    uint16_t cnt = counts[inf->h_len];
    if ((int32_t)inf->h_code - (int32_t)inf->h_first < (int32_t)cnt) {
      *symOut = syms[inf->h_index + (inf->h_code - inf->h_first)];
      huffResetStep(inf);
      return 1;
    }
    inf->h_index = (uint16_t)(inf->h_index + cnt);
    inf->h_first = (uint16_t)((inf->h_first + cnt) << 1);
    if (inf->h_len >= 15) return -1;
  }
}

static bool infEmitByte(OtaDelta* d, uint8_t b) {
  OtaDeltaInflate* inf = &d->inf;
  inf->win[inf->wpos] = b;
  inf->wpos = (uint16_t)((inf->wpos + 1u) & (OTA_DELTA_WIN_SIZE - 1u));
  if (inf->wtotal < OTA_DELTA_WIN_SIZE) inf->wtotal++;
  return feedOpByte(d, b);
}

static bool infFeed(OtaDelta* d, const uint8_t* in, size_t inLen) {
  OtaDeltaInflate* inf = &d->inf;
  for (;;) {
    switch (inf->state) {
      case INF_BLK_HDR:
        if (!infNeedBits(inf, 3, &in, &inLen)) return true;
        inf->bfinal = (uint8_t)infTakeBits(inf, 1);
        inf->btype = (uint8_t)infTakeBits(inf, 2);
        if (inf->btype == 0) {
          uint8_t drop = (uint8_t)(inf->bitcnt & 7u);
          if (drop) infTakeBits(inf, drop);
          inf->state = INF_STORED_LEN;
        } else if (inf->btype == 1) {
          huffBuildFixed(inf);
          huffResetStep(inf);
          inf->state = INF_LIT_SYM;
        } else if (inf->btype == 2) {
          inf->state = INF_DYN_HDR;
        } else {
          return deltaFail(d, "inf btype");
        }
        break;

      case INF_STORED_LEN:
        if (!infNeedBits(inf, 16, &in, &inLen)) return true;
        inf->stored_len = (uint16_t)infTakeBits(inf, 16);
        inf->state = INF_STORED_NLEN;
        break;

      case INF_STORED_NLEN:
        if (!infNeedBits(inf, 16, &in, &inLen)) return true;
        inf->stored_nlen = (uint16_t)infTakeBits(inf, 16);
        if ((uint16_t)(inf->stored_len ^ 0xFFFFu) != inf->stored_nlen) {
          return deltaFail(d, "inf nlen");
        }
        inf->state = INF_STORED_DATA;
        break;

      case INF_STORED_DATA:
        while (inf->stored_len > 0) {
          uint8_t b;
          if (inf->bitcnt >= 8) {
            b = (uint8_t)infTakeBits(inf, 8);
          } else if (inLen > 0) {
            b = *in++;
            inLen--;
          } else {
            return true;
          }
          if (!infEmitByte(d, b)) return false;
          inf->stored_len--;
        }
        inf->state = inf->bfinal ? INF_DONE : INF_BLK_HDR;
        if (inf->state == INF_DONE) inf->done = true;
        break;

      case INF_DYN_HDR:
        if (!infNeedBits(inf, 14, &in, &inLen)) return true;
        inf->hlit = (uint16_t)(infTakeBits(inf, 5) + 257u);
        inf->hdist = (uint16_t)(infTakeBits(inf, 5) + 1u);
        inf->hclen = (uint16_t)(infTakeBits(inf, 4) + 4u);
        if (inf->hlit > 286u || inf->hdist > 30u || inf->hclen > 19u) {
          return deltaFail(d, "inf dynhdr");
        }
        memset(inf->lens, 0, sizeof(inf->lens));
        inf->idx = 0;
        inf->state = INF_DYN_CL_LENS;
        break;

      case INF_DYN_CL_LENS:
        while (inf->idx < inf->hclen) {
          if (!infNeedBits(inf, 3, &in, &inLen)) return true;
          inf->lens[kClOrder[inf->idx++]] = (uint8_t)infTakeBits(inf, 3);
        }
        if (!huffBuild(inf->cl.counts, inf->cl.syms, inf->lens, 19)) {
          return deltaFail(d, "inf clhuff");
        }
        memset(inf->lens, 0, sizeof(inf->lens));
        inf->idx = 0;
        huffResetStep(inf);
        inf->state = INF_DYN_LENS_SYM;
        break;

      case INF_DYN_LENS_SYM: {
        uint16_t total = (uint16_t)(inf->hlit + inf->hdist);
        if (inf->idx >= total) {
          if (inf->lens[256] == 0) return deltaFail(d, "inf noeob");
          if (!huffBuild(inf->lit.counts, inf->lit.syms, inf->lens, inf->hlit)) {
            return deltaFail(d, "inf lithuff");
          }
          if (!huffBuild(inf->dist.counts, inf->dist.syms, inf->lens + inf->hlit, inf->hdist)) {
            return deltaFail(d, "inf disthuff");
          }
          huffResetStep(inf);
          inf->state = INF_LIT_SYM;
          break;
        }
        uint16_t sym = 0;
        int rc = infDecodeHuff(inf, inf->cl.counts, inf->cl.syms, &in, &inLen, &sym);
        if (rc == 0) return true;
        if (rc < 0) return deltaFail(d, "inf clsym");
        if (sym < 16u) {
          inf->lens[inf->idx++] = (uint8_t)sym;
        } else if (sym == 16u) {
          if (inf->idx == 0) return deltaFail(d, "inf rep0");
          inf->rep_val = inf->lens[inf->idx - 1];
          inf->extra_bits = 2;
          inf->match_len = 3;
          inf->state = INF_DYN_LENS_EXTRA;
        } else if (sym == 17u) {
          inf->rep_val = 0;
          inf->extra_bits = 3;
          inf->match_len = 3;
          inf->state = INF_DYN_LENS_EXTRA;
        } else if (sym == 18u) {
          inf->rep_val = 0;
          inf->extra_bits = 7;
          inf->match_len = 11;
          inf->state = INF_DYN_LENS_EXTRA;
        } else {
          return deltaFail(d, "inf clsym");
        }
        break;
      }

      case INF_DYN_LENS_EXTRA: {
        if (!infNeedBits(inf, inf->extra_bits, &in, &inLen)) return true;
        uint16_t rep = (uint16_t)(inf->match_len + infTakeBits(inf, inf->extra_bits));
        uint16_t total = (uint16_t)(inf->hlit + inf->hdist);
        if ((uint32_t)inf->idx + rep > total) return deltaFail(d, "inf repovf");
        while (rep--) inf->lens[inf->idx++] = inf->rep_val;
        inf->state = INF_DYN_LENS_SYM;
        break;
      }

      case INF_LIT_SYM: {
        uint16_t sym = 0;
        int rc = infDecodeHuff(inf, inf->lit.counts, inf->lit.syms, &in, &inLen, &sym);
        if (rc == 0) return true;
        if (rc < 0) return deltaFail(d, "inf litsym");
        if (sym < 256u) {
          if (!infEmitByte(d, (uint8_t)sym)) return false;
        } else if (sym == 256u) {
          inf->state = inf->bfinal ? INF_DONE : INF_BLK_HDR;
          if (inf->state == INF_DONE) inf->done = true;
        } else if (sym <= 285u) {
          uint16_t li = (uint16_t)(sym - 257u);
          inf->match_len = kLenBase[li];
          inf->extra_bits = kLenExtra[li];
          if (inf->extra_bits) {
            inf->state = INF_LEN_EXTRA;
          } else {
            huffResetStep(inf);
            inf->state = INF_DIST_SYM;
          }
        } else {
          return deltaFail(d, "inf litsym");
        }
        break;
      }

      case INF_LEN_EXTRA:
        if (!infNeedBits(inf, inf->extra_bits, &in, &inLen)) return true;
        inf->match_len = (uint16_t)(inf->match_len + infTakeBits(inf, inf->extra_bits));
        huffResetStep(inf);
        inf->state = INF_DIST_SYM;
        break;

      case INF_DIST_SYM: {
        uint16_t sym = 0;
        int rc = infDecodeHuff(inf, inf->dist.counts, inf->dist.syms, &in, &inLen, &sym);
        if (rc == 0) return true;
        if (rc < 0 || sym >= 30u) return deltaFail(d, "inf distsym");
        inf->match_dist = kDistBase[sym];
        inf->extra_bits = kDistExtra[sym];
        if (inf->extra_bits) {
          inf->state = INF_DIST_EXTRA;
        } else {
          if (inf->match_dist == 0 || inf->match_dist > OTA_DELTA_WIN_SIZE ||
              inf->match_dist > inf->wtotal) {
            return deltaFail(d, "inf dist");
          }
          for (uint16_t k = 0; k < inf->match_len; k++) {
            uint8_t b = inf->win[(inf->wpos - inf->match_dist) & (OTA_DELTA_WIN_SIZE - 1u)];
            if (!infEmitByte(d, b)) return false;
          }
          huffResetStep(inf);
          inf->state = INF_LIT_SYM;
        }
        break;
      }

      case INF_DIST_EXTRA:
        if (!infNeedBits(inf, inf->extra_bits, &in, &inLen)) return true;
        inf->match_dist = (uint16_t)(inf->match_dist + infTakeBits(inf, inf->extra_bits));
        if (inf->match_dist == 0 || inf->match_dist > OTA_DELTA_WIN_SIZE ||
            inf->match_dist > inf->wtotal) {
          return deltaFail(d, "inf dist");
        }
        for (uint16_t k = 0; k < inf->match_len; k++) {
          uint8_t b = inf->win[(inf->wpos - inf->match_dist) & (OTA_DELTA_WIN_SIZE - 1u)];
          if (!infEmitByte(d, b)) return false;
        }
        huffResetStep(inf);
        inf->state = INF_LIT_SYM;
        break;

      case INF_DONE:
        if (inLen > 0 || inf->bitcnt >= 8) {
          return deltaFail(d, "inf trail");
        }
        return true;
    }
  }
}

void otaDeltaInit(OtaDelta* d, const uint8_t* base, uint32_t baseSize, uint32_t targetSize,
                  OtaDeltaOutFn outFn, void* outCtx) {
  memset(d, 0, sizeof(*d));
  d->base = base;
  d->base_size = baseSize;
  d->target_size = targetSize;
  d->out_fn = outFn;
  d->out_ctx = outCtx;
  if (!base || !outFn || baseSize <= 4096u || baseSize > OTA_DELTA_MAX_IMAGE ||
      targetSize <= 4096u || targetSize > OTA_DELTA_MAX_IMAGE) {
    deltaFail(d, "delta args");
  }
}

bool otaDeltaFeed(OtaDelta* d, const uint8_t* data, size_t len) {
  if (!d || d->failed) return false;
  if (len == 0) return true;
  if (!data) return deltaFail(d, "delta null");

  if (d->hdr_n < 16u) {
    size_t need = 16u - d->hdr_n;
    size_t take = (len < need) ? len : need;
    memcpy(d->hdr + d->hdr_n, data, take);
    d->hdr_n = (uint8_t)(d->hdr_n + take);
    data += take;
    len -= take;
    if (d->hdr_n < 16u) return true;

    if (d->hdr[0] != 'R' || d->hdr[1] != 'K' || d->hdr[2] != 'D' || d->hdr[3] != '1') {
      return deltaFail(d, "delta magic");
    }
    d->flags = d->hdr[4];
    if ((d->flags != 0u && d->flags != FLAG_DEFLATE12) ||
        d->hdr[5] != 0u || d->hdr[6] != 0u || d->hdr[7] != 0u) {
      return deltaFail(d, "delta flags");
    }
    uint32_t bsz = readU32LE(d->hdr + 8);
    uint32_t tsz = readU32LE(d->hdr + 12);
    if (bsz != d->base_size || tsz != d->target_size) {
      return deltaFail(d, "delta hdrsz");
    }
    if (len == 0) return true;
  }

  if (d->flags & FLAG_DEFLATE12) {
    return infFeed(d, data, len);
  }
  for (size_t i = 0; i < len; i++) {
    if (!feedOpByte(d, data[i])) return false;
  }
  return true;
}

bool otaDeltaFinish(OtaDelta* d) {
  if (!d || d->failed) return false;
  if (d->hdr_n < 16u) return deltaFail(d, "delta short");
  if ((d->flags & FLAG_DEFLATE12) && !d->inf.done) {
    return deltaFail(d, "inf trunc");
  }
  if (!d->saw_end || d->out_pos != d->target_size) {
    return deltaFail(d, "delta trunc");
  }
  return flushOut(d);
}
