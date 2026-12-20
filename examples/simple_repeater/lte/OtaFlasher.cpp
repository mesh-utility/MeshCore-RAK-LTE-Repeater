#include "OtaFlasher.h"

#if defined(LTE_OTA) && LTE_OTA

// Streaming flasher for a single-bank nRF52840 (RAK4631 + RAK5860).
//
// The app image is ~487 KB and RAM is 256 KB, so the image cannot be staged
// in RAM. The verify pass (normal code) reads UFS:ota.bin once and stores a
// CRC-32 per 4 KB page. This file then:
//   1. quiesces the radio, LittleFS, SoftDevice, and IRQs in normal code;
//   2. jumps to .data.ota_ram (startup copies .data* into RAM);
//   3. dry-runs every page from the modem (CRC-32, no flash writes);
//   4. erases app page 0 so a power loss makes the bootloader treat the app
//      as absent (both vectors 0xFFFFFFFF);
//   5. rewrites the bootloader settings page only when otaGate said so;
//   6. writes pages 1..N-1, then page 0 last and in reverse word order so
//      the stack pointer and reset vector are the last words written;
//   7. records a result in PERSISTENT_RAM and resets.
//
// A page that still fails CRC after the point of no return is retried for
// about five minutes, then the result is recorded and the chip resets. The
// app is absent, so the bootloader stays in DFU. Recover with a double-tap
// reset and a UF2, or a USB .zip DFU. No half-written app can boot: page 0's
// vectors are written last, and a rewritten settings CRC would also fail.
//
// Reset does not power the BG77 off. The next boot probes AT before any
// PWRKEY pulse, so a module that is still on is not toggled off.
//
// RAM code must not call or load anything in the app flash (0x26000..0xED000).
// Constants it needs are fields of OtaCtx. There is no switch, no libc, and
// no divide. check-ota-ram.py enforces the branch and literal-pool rule.

#include <Arduino.h>
#include <InternalFileSystem.h>
#include <nrf.h>
#include <nrf_sdm.h>
#include <string.h>

#include "target.h"

#include <stddef.h>

static constexpr uint32_t kPersistMagic = 0x4F544131u;
static constexpr uint32_t kGuardXor = 0xA5A5A5A5u;
static constexpr uint32_t kCodeOk = 1;
static constexpr uint32_t kCodeDry = 2;
static constexpr uint32_t kCodeRead = 3;
static constexpr uint32_t kCodeWrite = 4;
static constexpr uint32_t kCodeSet = 5;
static constexpr uint32_t kCodeGuard = 6;

struct BlMirror {
  uint16_t bank_0;
  uint16_t bank_0_crc;
  uint16_t bank_1;
  uint16_t pad;
  uint32_t bank_0_size;
  uint32_t sd_image_size;
  uint32_t bl_image_size;
  uint32_t app_image_size;
  uint32_t sd_image_start;
};
static_assert(offsetof(BlMirror, bank_0) == 0, "bank_0");
static_assert(offsetof(BlMirror, bank_0_crc) == 2, "bank_0_crc");
static_assert(offsetof(BlMirror, bank_1) == 4, "bank_1");
static_assert(offsetof(BlMirror, bank_0_size) == 8, "bank_0_size");
static_assert(offsetof(BlMirror, sd_image_size) == 12, "sd");
static_assert(offsetof(BlMirror, bl_image_size) == 16, "bl");
static_assert(offsetof(BlMirror, app_image_size) == 20, "app");
static_assert(offsetof(BlMirror, sd_image_start) == 24, "sdstart");

extern "C" {
__attribute__((section(".persistent_ota"), used)) volatile struct {
  uint32_t magic;
  uint16_t code;
  uint16_t page;
  uint32_t size;
  uint32_t guard;
} g_ota_persist;
}

static char gFlashText[64] = "none";
static bool gFlashOk = false;

static void copyText(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  if (!src) src = "";
  size_t i = 0;
  while (src[i] && i + 1 < cap) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = 0;
}

void otaPersistBoot(char* text, size_t cap) {
  uint32_t magic = g_ota_persist.magic;
  uint16_t code = g_ota_persist.code;
  uint16_t page = g_ota_persist.page;
  uint32_t size = g_ota_persist.size;
  uint32_t guard = g_ota_persist.guard;
  uint32_t w1 = (uint32_t)code | ((uint32_t)page << 16);
  uint32_t expect = magic ^ w1 ^ size ^ kGuardXor;
  gFlashOk = false;
  copyText(gFlashText, sizeof(gFlashText), "none");
  if (magic == kPersistMagic && guard == expect) {
    if (code == kCodeOk) {
      snprintf(gFlashText, sizeof(gFlashText), "ok %luB", (unsigned long)size);
      gFlashOk = true;
    } else if (code == kCodeDry) {
      snprintf(gFlashText, sizeof(gFlashText), "dryrun fail p%u -> old app kept", (unsigned)page);
    } else if (code == kCodeRead) {
      snprintf(gFlashText, sizeof(gFlashText), "read fail p%u -> bootloader", (unsigned)page);
    } else if (code == kCodeWrite) {
      snprintf(gFlashText, sizeof(gFlashText), "write fail p%u -> bootloader", (unsigned)page);
    } else if (code == kCodeSet) {
      copyText(gFlashText, sizeof(gFlashText), "settings fail -> bootloader");
    } else if (code == kCodeGuard) {
      copyText(gFlashText, sizeof(gFlashText),
               page == 0 ? "guard fail -> old app kept" : "guard fail -> bootloader");
    }
  }
  g_ota_persist.magic = 0;
  if (text && cap) copyText(text, cap, gFlashText);
}

const char* otaPersistText() { return gFlashText; }
void otaPersistSetText(const char* text) { copyText(gFlashText, sizeof(gFlashText), text); }
bool otaPersistOk() { return gFlashOk; }

uint16_t otaCrc16(const uint8_t* data, size_t len, uint16_t crc) {
  // Same bytes as Nordic crc16_compute (CRC-16/CCITT-FALSE, init 0xFFFF).
  for (size_t i = 0; i < len; i++) {
    crc = (uint8_t)(crc >> 8) | (uint16_t)(crc << 8);
    crc ^= data[i];
    crc ^= (uint8_t)(crc & 0xFF) >> 4;
    crc ^= (uint16_t)((crc << 8) << 4);
    crc ^= (uint16_t)(((crc & 0xFF) << 4) << 1);
  }
  return crc;
}

uint32_t otaCrc32(const uint8_t* data, size_t len, uint32_t crc) {
  // IEEE reflected, poly 0xEDB88320. Caller inits with 0xFFFFFFFF and xors
  // 0xFFFFFFFF once at the end of a page or the buffer. No lookup table.
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) {
      uint32_t bit = crc & 1u;
      crc >>= 1;
      if (bit) crc ^= 0xEDB88320u;
    }
  }
  return crc;
}

static bool overlap(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen) {
  if (alen == 0 || blen == 0) return false;
  uint64_t ae = (uint64_t)a + alen;
  uint64_t be = (uint64_t)b + blen;
  return (uint64_t)a < be && (uint64_t)b < ae;
}

static void gateErr(OtaGate* out, const char* why) {
  out->ok = false;
  out->settings = OtaSettingsAct::Leave;
  out->old_size = 0;
  copyText(out->err, sizeof(out->err), why);
}

bool otaGate(uint32_t size, const uint8_t* vec8, OtaGate* out) {
  if (!out) return false;
  out->ok = false;
  out->settings = OtaSettingsAct::Leave;
  out->old_size = 0;
  out->err[0] = 0;

  if (NRF_UICR->NRFFW[0] != 0x000F4000u) {
    gateErr(out, "uicr bootloader");
    return false;
  }

  bool lockApp = false;
  bool lockSet = false;
  for (int i = 0; i < 8; i++) {
    uint32_t addr = NRF_ACL->ACL[i].ADDR;
    uint32_t sz = NRF_ACL->ACL[i].SIZE;
    uint32_t perm = NRF_ACL->ACL[i].PERM;
    if (sz == 0) continue;
    if ((perm & 0x2u) == 0) continue; // write-disable bit
    if (overlap(addr, sz, kOtaAppBase, kOtaMaxSize)) lockApp = true;
    if (overlap(addr, sz, kOtaSettings, kOtaPage)) lockSet = true;
  }
  if (lockApp) {
    gateErr(out, "acl locks app flash");
    return false;
  }
  if (size != 0 && (size <= kOtaPage || size > kOtaMaxSize)) {
    gateErr(out, "size");
    return false;
  }
  if (vec8 && size != 0) {
    uint32_t sp = (uint32_t)vec8[0] | ((uint32_t)vec8[1] << 8) | ((uint32_t)vec8[2] << 16) |
                  ((uint32_t)vec8[3] << 24);
    uint32_t reset = (uint32_t)vec8[4] | ((uint32_t)vec8[5] << 8) | ((uint32_t)vec8[6] << 16) |
                     ((uint32_t)vec8[7] << 24);
    if ((sp & 3u) || sp < 0x20000000u || sp > 0x20040000u) {
      gateErr(out, "vector");
      return false;
    }
    if ((reset & 1u) == 0) {
      gateErr(out, "vector");
      return false;
    }
    uint32_t tgt = reset & ~1u;
    if (tgt < kOtaAppBase || tgt >= kOtaAppBase + size) {
      gateErr(out, "vector");
      return false;
    }
  }

  const BlMirror* s = (const BlMirror*)kOtaSettings;
  uint16_t bank = s->bank_0;
  uint16_t crc = s->bank_0_crc;
  uint32_t bsz = s->bank_0_size;
  if (bsz > kOtaPage && bsz <= kOtaMaxSize) out->old_size = bsz;

  // UF2 leaves bank_0=0x0001 and bank_0_crc=0. Do not touch the page.
  if (bank == 0x0001u && crc == 0) {
    out->settings = OtaSettingsAct::Leave;
  } else if (!lockSet) {
    out->settings = OtaSettingsAct::Rewrite;
  } else if (bank == 0xFFFFu) {
    // ACL write-protect of the settings page is only done by bootloader
    // 0.11.0+ (Feb 2026), which also accepts bank_0==0xFFFF plus a plausible
    // vector table. Leave the page alone.
    out->settings = OtaSettingsAct::Leave;
  } else {
    gateErr(out, "bootloader locks settings; flash once by UF2 to enable OTA");
    return false;
  }
  out->ok = true;
  out->err[0] = 0;
  return true;
}

// Every field the RAM code needs. Filled in normal code before the jump.
// page_crc[] is filled by the verify pass and must not be wiped here.
struct OtaCtx {
  uint32_t uart;
  uint32_t nvmc;
  uint32_t wdt;
  uint32_t pin_tx;
  uint32_t pin_rx;
  uint32_t pin_disc;
  uint32_t baud;
  uint32_t app_base;
  uint32_t app_limit;
  uint32_t settings_addr;
  uint32_t page_size;
  uint32_t persist;
  uint32_t magic;
  uint32_t guard_xor;
  uint32_t crc_poly;
  uint32_t wdt_rr;
  uint32_t aircr;
  uint32_t aircr_val;
  uint32_t image_size;
  uint32_t page_count;
  uint32_t old_size;
  uint32_t handle;
  uint32_t settings_act;
  uint32_t crc16;
  uint32_t spin_byte;
  uint32_t spin_gap;
  uint32_t past;
  char s_cr[2];
  char s_at[4];
  char s_ok[3];
  char s_connect[8];
  char s_error[6];
  char s_down[5];
  char s_seek[12];
  char s_read[12];
  char s_close[13];
  char s_open[16];
  char s_endq[6];
  char s_comma[2];
  char s_zero[2];
  char s_qpowd[13];
  char name[44];
  uint32_t page_crc[kOtaMaxPages];
  uint8_t page[kOtaPage];
  uint8_t settings[kOtaPage];
};

static OtaCtx gCtx;

uint8_t* otaPageBuf() { return gCtx.page; }
uint32_t* otaPageCrcs() { return gCtx.page_crc; }

#define OTA_RAM                                                     \
  __attribute__((section(".data.ota_ram"), noinline, long_call,     \
                 used, noipa))                                      \
  __attribute__((optimize("-O2", "-fno-tree-loop-distribute-patterns", \
                          "-fno-jump-tables", "-fno-builtin")))

extern "C" {

OTA_RAM void ota_ram_mark_begin(void) { __asm volatile("nop"); }
void ota_ram_mark_end(void);
void ota_ram_qpowd(OtaCtx* c);

OTA_RAM void ota_ram_wdt(OtaCtx* c) {
  volatile uint32_t* w = (volatile uint32_t*)c->wdt;
  if (w[0x400 / 4] == 0) return;
  uint32_t en = w[0x508 / 4];
  uint32_t i = 0;
  while (i < 8u) {
    if (en & (1u << i)) w[(0x600 / 4) + i] = c->wdt_rr;
    i++;
  }
}

OTA_RAM void ota_ram_spin(OtaCtx* c, uint32_t n) {
  while (n) {
    ota_ram_wdt(c);
    n--;
  }
}

OTA_RAM void ota_ram_reset(OtaCtx* c) {
  __asm volatile("dsb 0xF" ::: "memory");
  *(volatile uint32_t*)c->aircr = c->aircr_val;
  __asm volatile("dsb 0xF" ::: "memory");
  while (1) ota_ram_wdt(c);
}

OTA_RAM void ota_ram_persist(OtaCtx* c, uint32_t code, uint32_t page) {
  volatile uint32_t* p = (volatile uint32_t*)c->persist;
  uint32_t w0 = c->magic;
  uint32_t w1 = (page << 16) | (code & 0xFFFFu);
  uint32_t w2 = c->image_size;
  uint32_t g = w0 ^ w1 ^ w2 ^ c->guard_xor;
  p[0] = w0;
  p[1] = w1;
  p[2] = w2;
  p[3] = g;
}

OTA_RAM void ota_ram_uart_init(OtaCtx* c) {
  volatile uint32_t* u = (volatile uint32_t*)c->uart;
  u[0x004 / 4] = 1;
  u[0x00C / 4] = 1;
  u[0x500 / 4] = 0;
  u[0x308 / 4] = 0xFFFFFFFFu;
  u[0x508 / 4] = c->pin_disc;
  u[0x50C / 4] = c->pin_tx;
  u[0x510 / 4] = c->pin_disc;
  u[0x514 / 4] = c->pin_rx;
  u[0x524 / 4] = c->baud;
  u[0x56C / 4] = 0;
  u[0x480 / 4] = 0xFu;
  u[0x108 / 4] = 0;
  u[0x11C / 4] = 0;
  u[0x500 / 4] = 4;
  u[0x000 / 4] = 1;
  u[0x008 / 4] = 1;
}

OTA_RAM void ota_ram_putc(OtaCtx* c, uint32_t ch) {
  volatile uint32_t* u = (volatile uint32_t*)c->uart;
  u[0x11C / 4] = 0;
  u[0x51C / 4] = ch & 0xFFu;
  uint32_t n = c->spin_byte;
  while (n) {
    ota_ram_wdt(c);
    if (u[0x11C / 4]) {
      u[0x11C / 4] = 0;
      return;
    }
    n--;
  }
}

OTA_RAM void ota_ram_puts(OtaCtx* c, const char* s) {
  while (*s) {
    ota_ram_putc(c, (uint32_t)(uint8_t)*s);
    s++;
  }
}

OTA_RAM int ota_ram_getc(OtaCtx* c, uint32_t spins) {
  volatile uint32_t* u = (volatile uint32_t*)c->uart;
  while (spins) {
    ota_ram_wdt(c);
    if (u[0x124 / 4]) {
      u[0x480 / 4] = 0xFu;
      u[0x124 / 4] = 0;
    }
    if (u[0x108 / 4]) {
      u[0x108 / 4] = 0;
      return (int)(u[0x518 / 4] & 0xFFu);
    }
    spins--;
  }
  return -1;
}

OTA_RAM void ota_ram_drain(OtaCtx* c) {
  uint32_t n = 64;
  while (n) {
    if (ota_ram_getc(c, c->spin_byte >> 4) < 0) return;
    n--;
  }
}

OTA_RAM int ota_ram_read_line(OtaCtx* c, char* dst, uint32_t cap) {
  uint32_t n = 0;
  if (cap == 0) return 0;
  while (n + 1 < cap) {
    int ch = ota_ram_getc(c, c->spin_byte);
    if (ch < 0) {
      dst[n] = 0;
      return 0;
    }
    if (ch == '\r') continue;
    if (ch == '\n') {
      dst[n] = 0;
      return 1;
    }
    dst[n++] = (char)ch;
  }
  dst[n] = 0;
  return 1;
}

OTA_RAM int ota_ram_eq(const char* a, const char* b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

OTA_RAM int ota_ram_has(const char* a, const char* b) {
  if (!*b) return 0;
  while (*a) {
    const char* p = a;
    const char* q = b;
    while (*q && *p == *q) {
      p++;
      q++;
    }
    if (*q == 0) return 1;
    a++;
  }
  return 0;
}

OTA_RAM uint32_t ota_ram_parse_u(const char* s) {
  uint32_t v = 0;
  while (*s == ' ') s++;
  while (*s >= '0' && *s <= '9') {
    v = (v << 3) + (v << 1) + (uint32_t)(*s - '0');
    s++;
  }
  return v;
}

OTA_RAM int ota_ram_colon_u(const char* s, uint32_t* out) {
  while (*s && *s != ':') s++;
  if (*s != ':') return 0;
  s++;
  while (*s == ' ') s++;
  if (*s < '0' || *s > '9') return 0;
  *out = ota_ram_parse_u(s);
  return 1;
}

OTA_RAM void ota_ram_add(char* d, const char* s) {
  while (*d) d++;
  while (*s) {
    *d = *s;
    d++;
    s++;
  }
  *d = 0;
}

OTA_RAM void ota_ram_add_u(char* d, uint32_t v) {
  while (*d) d++;
  char tmp[11];
  int n = 0;
  if (v == 0) {
    tmp[n++] = '0';
  } else {
    while (v && n < 10) {
      uint32_t q = 0;
      uint32_t x = v;
      while (x >= 10u) {
        x -= 10u;
        q++;
      }
      tmp[n++] = (char)('0' + (int)x);
      v = q;
    }
  }
  while (n > 0) {
    n--;
    *d = tmp[n];
    d++;
  }
  *d = 0;
}

OTA_RAM void ota_ram_copy(char* d, const char* s) {
  while (*s) {
    *d = *s;
    d++;
    s++;
  }
  *d = 0;
}

OTA_RAM int ota_ram_wait_ok(OtaCtx* c) {
  char line[80];
  uint32_t i = 0;
  while (i < 16u) {
    ota_ram_wdt(c);
    if (!ota_ram_read_line(c, line, 80)) return 0;
    if (line[0] == 0) {
      i++;
      continue;
    }
    if (ota_ram_eq(line, c->s_ok)) return 1;
    if (ota_ram_has(line, c->s_error)) return 0;
    i++;
  }
  return 0;
}

OTA_RAM void ota_ram_sync(OtaCtx* c) {
  ota_ram_drain(c);
  ota_ram_puts(c, c->s_at);
  (void)ota_ram_wait_ok(c);
}

OTA_RAM int ota_ram_reopen(OtaCtx* c) {
  char cmd[80];
  char line[80];
  ota_ram_copy(cmd, c->s_close);
  ota_ram_add_u(cmd, c->handle);
  ota_ram_add(cmd, c->s_cr);
  ota_ram_puts(c, cmd);
  (void)ota_ram_wait_ok(c);
  ota_ram_copy(cmd, c->s_open);
  ota_ram_add(cmd, c->name);
  ota_ram_add(cmd, c->s_endq);
  ota_ram_puts(c, cmd);
  uint32_t handle = 0;
  int have = 0;
  int sawOk = 0;
  uint32_t i = 0;
  while (i < 16u) {
    if (!ota_ram_read_line(c, line, 80)) return 0;
    if (ota_ram_eq(line, c->s_ok)) sawOk = 1;
    else if (ota_ram_has(line, c->s_error)) return 0;
    else if (ota_ram_colon_u(line, &handle)) have = 1;
    if (sawOk && have) {
      c->handle = handle;
      return 1;
    }
    i++;
  }
  return 0;
}

OTA_RAM uint32_t ota_ram_off(OtaCtx* c, uint32_t page) {
  uint32_t off = 0;
  uint32_t i = 0;
  while (i < page) {
    off += c->page_size;
    i++;
  }
  return off;
}

OTA_RAM uint32_t ota_ram_crc_page(OtaCtx* c, uint32_t n) {
  uint32_t crc = 0xFFFFFFFFu;
  uint32_t i = 0;
  while (i < n) {
    ota_ram_wdt(c);
    crc ^= c->page[i];
    uint32_t b = 0;
    while (b < 8u) {
      uint32_t bit = crc & 1u;
      crc >>= 1;
      if (bit) crc ^= c->crc_poly;
      b++;
    }
    i++;
  }
  return crc ^ 0xFFFFFFFFu;
}

OTA_RAM int ota_ram_read_once(OtaCtx* c, uint32_t page) {
  char cmd[80];
  char line[80];
  uint32_t off = ota_ram_off(c, page);
  uint32_t want = c->page_size;
  if (off >= c->image_size) return 0;
  if (c->image_size - off < want) want = c->image_size - off;

  ota_ram_copy(cmd, c->s_seek);
  ota_ram_add_u(cmd, c->handle);
  ota_ram_add(cmd, c->s_comma);
  ota_ram_add_u(cmd, off);
  ota_ram_add(cmd, c->s_comma);
  ota_ram_add(cmd, c->s_zero);
  ota_ram_add(cmd, c->s_cr);
  ota_ram_puts(c, cmd);
  if (!ota_ram_wait_ok(c)) return 0;

  ota_ram_copy(cmd, c->s_read);
  ota_ram_add_u(cmd, c->handle);
  ota_ram_add(cmd, c->s_comma);
  ota_ram_add_u(cmd, want);
  ota_ram_add(cmd, c->s_cr);
  ota_ram_puts(c, cmd);

  uint32_t n = 0;
  int saw = 0;
  uint32_t lines = 0;
  while (lines < 16u) {
    if (!ota_ram_read_line(c, line, 80)) return 0;
    if (ota_ram_has(line, c->s_error)) return 0;
    if (ota_ram_has(line, c->s_connect)) {
      uint32_t v = 0;
      if (!ota_ram_colon_u(line, &v)) {
        const char* p = line;
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        if (*p < '0' || *p > '9') return 0;
        v = ota_ram_parse_u(p);
      }
      n = v;
      saw = 1;
      break;
    }
    lines++;
  }
  if (!saw) return 0;
  // A length past the page is not drained: a bad parse must not spin for minutes.
  if (n > c->page_size) return 0;
  if (n != want) {
    uint32_t drop = n;
    while (drop) {
      if (ota_ram_getc(c, c->spin_byte) < 0) return 0;
      drop--;
    }
    (void)ota_ram_wait_ok(c);
    return 0;
  }
  uint32_t i = 0;
  while (i < n) {
    int ch = ota_ram_getc(c, c->spin_byte);
    if (ch < 0) return 0;
    c->page[i] = (uint8_t)ch;
    i++;
  }
  while (i < c->page_size) {
    c->page[i] = 0xFF;
    i++;
  }
  if (!ota_ram_wait_ok(c)) return 0;
  if (page >= c->page_count) return 0;
  uint32_t crc = ota_ram_crc_page(c, n);
  if (crc != c->page_crc[page]) return 0;
  return 1;
}

OTA_RAM int ota_ram_read_page(OtaCtx* c, uint32_t page, int post) {
  uint32_t rounds = post ? 40u : 1u;
  while (rounds) {
    uint32_t attempt = 0;
    while (attempt < 8u) {
      if (ota_ram_read_once(c, page)) return 1;
      ota_ram_drain(c);
      ota_ram_spin(c, c->spin_gap);
      ota_ram_sync(c);
      if ((attempt & 3u) == 3u) {
        if (!ota_ram_reopen(c)) ota_ram_sync(c);
      }
      attempt++;
    }
    if (!post) break;
    ota_ram_spin(c, c->spin_gap);
    rounds--;
  }
  return 0;
}

OTA_RAM void ota_ram_nvmc_wait(OtaCtx* c) {
  volatile uint32_t* n = (volatile uint32_t*)c->nvmc;
  uint32_t spins = c->spin_byte;
  while (spins) {
    ota_ram_wdt(c);
    if (n[0x400 / 4]) return;
    spins--;
  }
}

OTA_RAM int ota_ram_addr_ok(OtaCtx* c, uint32_t addr) {
  uint32_t mask = c->page_size - 1u;
  if (addr & mask) return 0;
  if (addr >= c->app_base && addr < c->app_limit) return 1;
  if (c->settings_act && addr == c->settings_addr) return 1;
  return 0;
}

OTA_RAM void ota_ram_fail_guard(OtaCtx* c) {
  ota_ram_persist(c, 6, c->past ? 1u : 0u);
  ota_ram_qpowd(c);
  ota_ram_reset(c);
  while (1) ota_ram_wdt(c);
}

OTA_RAM void ota_ram_qpowd(OtaCtx* c) {
  // No AT+QPOWD. The symbol stays so the RAM flasher layout is unchanged.
  (void)c;
  __asm volatile("nop");
}

OTA_RAM uint32_t ota_ram_word(const uint8_t* p, uint32_t i) {
  uint32_t o = i << 2;
  uint32_t w = p[o];
  w |= ((uint32_t)p[o + 1]) << 8;
  w |= ((uint32_t)p[o + 2]) << 16;
  w |= ((uint32_t)p[o + 3]) << 24;
  return w;
}

OTA_RAM void ota_ram_erase(OtaCtx* c, uint32_t addr) {
  if (!ota_ram_addr_ok(c, addr)) {
    ota_ram_fail_guard(c);
    while (1) ota_ram_wdt(c);
  }
  volatile uint32_t* n = (volatile uint32_t*)c->nvmc;
  ota_ram_nvmc_wait(c);
  n[0x504 / 4] = 2;
  n[0x508 / 4] = addr;
  ota_ram_nvmc_wait(c);
  n[0x504 / 4] = 0;
}

OTA_RAM int ota_ram_program(OtaCtx* c, uint32_t addr, const uint8_t* src, int reverse) {
  if (!ota_ram_addr_ok(c, addr)) {
    ota_ram_fail_guard(c);
    while (1) ota_ram_wdt(c);
  }
  volatile uint32_t* n = (volatile uint32_t*)c->nvmc;
  uint32_t words = c->page_size >> 2;
  ota_ram_nvmc_wait(c);
  n[0x504 / 4] = 1;
  if (!reverse) {
    uint32_t i = 0;
    while (i < words) {
      ota_ram_wdt(c);
      uint32_t w = ota_ram_word(src, i);
      *(volatile uint32_t*)(addr + (i << 2)) = w;
      ota_ram_nvmc_wait(c);
      i++;
    }
  } else {
    uint32_t i = words;
    while (i > 0) {
      ota_ram_wdt(c);
      i--;
      uint32_t w = ota_ram_word(src, i);
      *(volatile uint32_t*)(addr + (i << 2)) = w;
      ota_ram_nvmc_wait(c);
    }
  }
  n[0x504 / 4] = 0;
  uint32_t i = 0;
  while (i < words) {
    ota_ram_wdt(c);
    uint32_t w = ota_ram_word(src, i);
    uint32_t r = *(volatile uint32_t*)(addr + (i << 2));
    if (w != r) return 0;
    i++;
  }
  return 1;
}

OTA_RAM void ota_ram_write_src(OtaCtx* c, uint32_t addr, const uint8_t* src, int reverse, uint32_t failCode,
                              uint32_t failPage) {
  uint32_t tries = 0;
  while (tries < 3u) {
    ota_ram_erase(c, addr);
    if (ota_ram_program(c, addr, src, reverse)) return;
    tries++;
  }
  ota_ram_persist(c, failCode, failPage);
  ota_ram_qpowd(c);
  ota_ram_reset(c);
  while (1) ota_ram_wdt(c);
}

OTA_RAM void ota_ram_give_up(OtaCtx* c, uint32_t code, uint32_t page) {
  ota_ram_persist(c, code, page);
  ota_ram_qpowd(c);
  ota_ram_reset(c);
  while (1) ota_ram_wdt(c);
}

OTA_RAM void ota_ram_entry(OtaCtx* c) {
  ota_ram_mark_begin();
  ota_ram_mark_end();
  volatile uint32_t* nvmc = (volatile uint32_t*)c->nvmc;
  nvmc[0x540 / 4] = 0;
  ota_ram_uart_init(c);
  ota_ram_sync(c);

  uint32_t page = 0;
  while (page < c->page_count) {
    if (!ota_ram_read_page(c, page, 0)) {
      ota_ram_give_up(c, 2, page);
      while (1) ota_ram_wdt(c);
    }
    page++;
  }

  // Point of no return: erase the vector page first. Pages 1..N-1 follow.
  // Page 0 is read again and written last, highest word first.
  c->past = 1;
  ota_ram_erase(c, c->app_base);

  if (c->settings_act) {
    ota_ram_write_src(c, c->settings_addr, c->settings, 0, 5, 0);
  }

  page = 1;
  while (page < c->page_count) {
    if (!ota_ram_read_page(c, page, 1)) {
      ota_ram_give_up(c, 3, page);
      while (1) ota_ram_wdt(c);
    }
    uint32_t addr = c->app_base + ota_ram_off(c, page);
    ota_ram_write_src(c, addr, c->page, 0, 4, page);
    page++;
  }

  // Leftover pages of a longer previous image. Never at or past app_limit.
  if (c->old_size > c->image_size) {
    uint32_t oldEnd = c->app_base;
    uint32_t left = c->old_size;
    while (left) {
      uint32_t step = c->page_size;
      if (left < step) step = left;
      oldEnd += c->page_size;
      if (left < c->page_size) left = 0;
      else left -= c->page_size;
    }
    if (oldEnd > c->app_limit) oldEnd = c->app_limit;
    uint32_t addr = c->app_base + ota_ram_off(c, c->page_count);
    while (addr < oldEnd) {
      ota_ram_erase(c, addr);
      addr += c->page_size;
    }
  }

  if (!ota_ram_read_page(c, 0, 1)) {
    ota_ram_give_up(c, 3, 0);
    while (1) ota_ram_wdt(c);
  }
  ota_ram_write_src(c, c->app_base, c->page, 1, 4, 0);

  ota_ram_persist(c, 1, 0);
  ota_ram_qpowd(c);
  ota_ram_reset(c);
  // noipa hides that reset does not return. Never fall back into erased flash.
  while (1) ota_ram_wdt(c);
}

OTA_RAM void ota_ram_mark_end(void) { __asm volatile("nop"); }

} // extern "C"

static void putStr(char* dst, size_t cap, const char* src) {
  size_t i = 0;
  if (!src) src = "";
  while (src[i] && i + 1 < cap) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = 0;
}

void otaEnterFlasher(const OtaFlashArgs& args) {
  if (args.page_count < 2 || args.page_count > kOtaMaxPages) return;
  if (args.image_size <= kOtaPage || args.image_size > kOtaMaxSize) return;
  if (args.settings == OtaSettingsAct::Rewrite && args.crc16 == 0) return;
  if (args.name[0] == 0) return;

  Serial.println("lte ota: flashing (serial stops)");
  Serial.flush();

  radio_driver.powerOff();
  InternalFS.end();

  gCtx.uart = 0x40002000u;
  gCtx.nvmc = 0x4001E000u;
  gCtx.wdt = 0x40010000u;
  gCtx.pin_tx = PIN_SERIAL1_TX;
  gCtx.pin_rx = PIN_SERIAL1_RX;
  gCtx.pin_disc = 0xFFFFFFFFu;
  gCtx.baud = 0x01D7E000u;
  gCtx.app_base = kOtaAppBase;
  gCtx.app_limit = kOtaAppLimit;
  gCtx.settings_addr = kOtaSettings;
  gCtx.page_size = kOtaPage;
  gCtx.persist = (uint32_t)&g_ota_persist;
  gCtx.magic = kPersistMagic;
  gCtx.guard_xor = kGuardXor;
  gCtx.crc_poly = 0xEDB88320u;
  gCtx.wdt_rr = 0x6E524635u;
  gCtx.aircr = 0xE000ED0Cu;
  gCtx.aircr_val = 0x05FA0004u;
  gCtx.image_size = args.image_size;
  gCtx.page_count = args.page_count;
  gCtx.old_size = args.old_size;
  gCtx.handle = args.handle;
  gCtx.settings_act = (args.settings == OtaSettingsAct::Rewrite) ? 1u : 0u;
  gCtx.crc16 = args.crc16;
  gCtx.spin_byte = 3000000u;
  gCtx.spin_gap = 8000000u;
  gCtx.past = 0;
  putStr(gCtx.s_cr, sizeof(gCtx.s_cr), "\r");
  putStr(gCtx.s_at, sizeof(gCtx.s_at), "AT\r");
  putStr(gCtx.s_ok, sizeof(gCtx.s_ok), "OK");
  putStr(gCtx.s_connect, sizeof(gCtx.s_connect), "CONNECT");
  putStr(gCtx.s_error, sizeof(gCtx.s_error), "ERROR");
  putStr(gCtx.s_down, sizeof(gCtx.s_down), "DOWN");
  putStr(gCtx.s_seek, sizeof(gCtx.s_seek), "AT+QFSEEK=");
  putStr(gCtx.s_read, sizeof(gCtx.s_read), "AT+QFREAD=");
  putStr(gCtx.s_close, sizeof(gCtx.s_close), "AT+QFCLOSE=");
  putStr(gCtx.s_open, sizeof(gCtx.s_open), "AT+QFOPEN=\"UFS:");
  putStr(gCtx.s_endq, sizeof(gCtx.s_endq), "\",2\r");
  putStr(gCtx.s_comma, sizeof(gCtx.s_comma), ",");
  putStr(gCtx.s_zero, sizeof(gCtx.s_zero), "0");
  // Unused. ota_ram_qpowd does not transmit it. Kept so OtaCtx layout stays put.
  putStr(gCtx.s_qpowd, sizeof(gCtx.s_qpowd), "");
  putStr(gCtx.name, sizeof(gCtx.name), args.name);

  if (gCtx.settings_act) {
    const uint8_t* src = (const uint8_t*)kOtaSettings;
    uint32_t i = 0;
    while (i < kOtaPage) {
      gCtx.settings[i] = src[i];
      i++;
    }
    gCtx.settings[0] = 0x01;
    gCtx.settings[1] = 0x00;
    gCtx.settings[2] = (uint8_t)(args.crc16 & 0xFF);
    gCtx.settings[3] = (uint8_t)((args.crc16 >> 8) & 0xFF);
    uint32_t sz = args.image_size;
    gCtx.settings[8] = (uint8_t)(sz & 0xFF);
    gCtx.settings[9] = (uint8_t)((sz >> 8) & 0xFF);
    gCtx.settings[10] = (uint8_t)((sz >> 16) & 0xFF);
    gCtx.settings[11] = (uint8_t)((sz >> 24) & 0xFF);
  }

  Serial.flush();
  Serial.end();

  uint8_t sdOn = 0;
  if (sd_softdevice_is_enabled(&sdOn) == 0 && sdOn) {
    (void)sd_softdevice_disable();
  }

  __disable_irq();
  for (int i = 0; i < 8; i++) {
    NVIC->ICER[i] = 0xFFFFFFFFu;
    NVIC->ICPR[i] = 0xFFFFFFFFu;
  }
  SysTick->CTRL = 0;

  NRF_UARTE0->TASKS_STOPRX = 1;
  NRF_UARTE0->TASKS_STOPTX = 1;
  NRF_UARTE0->ENABLE = 0;

  NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
  NRF_CLOCK->TASKS_HFCLKSTART = 1;
  for (uint32_t i = 0; i < 1000000u && NRF_CLOCK->EVENTS_HFCLKSTARTED == 0; i++) {
  }

  ota_ram_entry(&gCtx);
  while (1) {
  }
}

#endif
