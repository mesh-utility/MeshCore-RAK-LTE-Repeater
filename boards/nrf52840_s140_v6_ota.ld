/* Linker script for the RAK4631 LTE repeater only.
 *
 * Same flash map as nrf52840_s140_v6.ld. A 32-byte NOLOAD window at
 * 0x20006000 holds the OTA result record (.persistent_ota) across
 * NVIC_SystemReset. The Adafruit bootloader RAM starts at 0x20008000,
 * so 0x20006000..0x20008000 is not used by the bootloader.
 * Upstream 1.19 has no clock-persistence section; this window is only
 * the OTA record. Other envs keep the stock script.
 *
 * The persistent output section is placed at an absolute address after
 * the common script so it does not move the location counter that
 * .bss ALIGN() consumes. App RAM starts at 0x20006020.
 */

SEARCH_DIR(.)
GROUP(-lgcc -lc -lnosys)

MEMORY
{
  FLASH (rx)     : ORIGIN = 0x26000, LENGTH = 0xED000 - 0x26000

  /* NOLOAD. Not cleared by the crt0 .bss wipe (that only covers RAM). */
  PERSISTENT_RAM (rwx) : ORIGIN = 0x20006000, LENGTH = 96

  /* SRAM required by Softdevice depend on
   * - Attribute Table Size (Number of Services and Characteristics)
   * - Vendor UUID count
   * - Max ATT MTU
   * - Concurrent connection peripheral + central + secure links
   * - Event Len, HVN queue, Write CMD queue
   */
  RAM (rwx) :  ORIGIN = 0x20006060, LENGTH = 0x20040000 - 0x20006060
}

SECTIONS
{
  . = ALIGN(4);
  .svc_data :
  {
    PROVIDE(__start_svc_data = .);
    KEEP(*(.svc_data))
    PROVIDE(__stop_svc_data = .);
  } > RAM

  .fs_data :
  {
    PROVIDE(__start_fs_data = .);
    KEEP(*(.fs_data))
    PROVIDE(__stop_fs_data = .);
  } > RAM
} INSERT AFTER .data;

INCLUDE "nrf52_common.ld"

SECTIONS
{
  .persistent 0x20006000 (NOLOAD) :
  {
    KEEP(*(.persistent_ota))
    . = ALIGN(32);
    KEEP(*(.persistent_crumb))
    . = ALIGN(4);
  } > PERSISTENT_RAM
  ASSERT(SIZEOF(.persistent) <= LENGTH(PERSISTENT_RAM), "persistent ram overflow")
}
