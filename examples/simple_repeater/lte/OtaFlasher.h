#pragma once

#include <stddef.h>
#include <stdint.h>

// Compiled only on the LTE repeater image. The stock repeater builds this
// translation unit empty.
#if defined(LTE_OTA) && LTE_OTA

static constexpr uint32_t kOtaAppBase = 0x00026000u;
static constexpr uint32_t kOtaAppLimit = 0x000ED000u;
static constexpr uint32_t kOtaSettings = 0x000FF000u;
static constexpr uint32_t kOtaPage = 4096u;
static constexpr uint32_t kOtaMaxSize = kOtaAppLimit - kOtaAppBase; // 0xC7000
static constexpr uint32_t kOtaMaxPages = kOtaMaxSize / kOtaPage;    // 199

// Bootloader settings action decided by otaGate().
enum class OtaSettingsAct : uint8_t { Leave = 0, Rewrite = 1 };

struct OtaGate {
  bool ok;
  OtaSettingsAct settings;
  uint32_t old_size; // bank_0_size if it looks like an app length, else 0
  char err[96];
};

// UICR + ACL + settings-page decision. size==0 skips the size check.
// vec8==nullptr skips the vector-table check (SP / reset). err is a short
// reason with no "Err - " prefix.
bool otaGate(uint32_t size, const uint8_t* vec8, OtaGate* out);

uint16_t otaCrc16(const uint8_t* data, size_t len, uint16_t crc);
uint32_t otaCrc32(const uint8_t* data, size_t len, uint32_t crc);

// Shared with the verify pass. The CRC table and the page buffer live here
// so the flasher does not copy them (a struct copy in RAM code would call
// memcpy in flash).
uint8_t* otaPageBuf();
uint32_t* otaPageCrcs();

// Persistent result from the previous boot. Text is "none" or a short phrase
// without the "last flash: " prefix. Cleared after it is read.
void otaPersistBoot(char* text, size_t cap);
const char* otaPersistText();
// Replaces the stored result text (used to add the delta/full suffix after boot).
void otaPersistSetText(const char* text);
// True when the last flash recorded success. The caller deletes UFS:ota.bin
// on a later modem session; this flag is not cleared by that.
bool otaPersistOk();

struct OtaFlashArgs {
  uint32_t image_size;
  uint32_t page_count;
  uint16_t crc16;
  uint32_t handle;
  uint32_t old_size;
  OtaSettingsAct settings;
  char name[44];
};

// Quiesce and jump to RAM. Does not return.
void otaEnterFlasher(const OtaFlashArgs& args);

#endif
