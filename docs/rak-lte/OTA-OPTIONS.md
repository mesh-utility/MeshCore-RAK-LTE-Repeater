# OTA paths

## No extra flash (implemented)

The LTE repeater image (`RAK_4631_repeater_lte`, `-D LTE_OTA=1`) updates the running app from the BG77 filesystem. There is no second flash chip and no bootloader fork. Commands, the manifest, the RAM flasher, power-loss recovery, and the bench script are in [README.md](README.md) under "Firmware OTA (no extra flash)".

SMS `start update` replies `use lte update start`. It does not start a download by itself. The command that does is `lte update start` (admin CLI, serial or remote).

## RAK15001 staging + forked bootloader (proposal, not implemented)

The rest of this file is the earlier external-flash plan. This firmware does not download into a RAK15001, and it does not depend on a forked bootloader. There is no helper MCU and no phone BLE-DFU step in the field.

The image the bootloader copies is a normal SoftDevice app: origin `0x26000`, length 815104 bytes (`boards/rak4631.json` `upload.maximum_size`, linker `boards/nrf52840_s140_v6.ld`). The stock Adafruit bootloader on this board is single-bank. It cannot keep two internal copies, so power loss during an internal erase/write is fatal unless the external flash still holds a good image and the bootloader can resume.

## Flash layout in the RAK15001 (proposal, not flashed)

The RAK15001 is a 2 MB SPI NOR (`0x200000`). Only VDD, GND, and the slot SPI pins are wired (datasheet). CS/SCK/MOSI/MISO are the same on every sensor slot. WP and HOLD depend on the slot. This map is a proposal for the bootloader fork:

| Region | Offset | Size | Contents |
| --- | --- | --- | --- |
| Control | `0x000000` | 4 KB (one sector) | Header below. Rewritten in place, or with a second 4 KB copy at `0x001000` if the part cannot update a sector safely. If a mirror sector is used, slot A starts at `0x002000` and slot B moves down by 4 KB. |
| Slot A | `0x001000` | `0x0E0000` (896 KB) | One app image, max 815104 bytes. The rest of the slot is unused. |
| Slot B | `0x0E1000` | `0x0E0000` (896 KB) | The other image. |
| Unused | `0x1C1000` | to end of 2 MB | Left empty. |

Header (little-endian), one sector, magic `0x52414B31` (`RAK1`):

| Field | Size | Meaning |
| --- | --- | --- |
| magic | u32 | `0x52414B31` or the sector is ignored. |
| seq | u32 | Increments on every committed header write. The higher seq wins if a mirror sector is used. |
| active_slot | u8 | `0` = A, `1` = B. The image the bootloader last booted successfully. |
| pending_slot | u8 | `0`, `1`, or `0xFF` if no update is waiting. |
| state | u8 | `0` empty, `1` writing, `2` staged (CRC ok, waiting for copy), `3` copying, `4` trial boot, `5` healthy. |
| reserved | u8 | `0`. |
| image_size | u32 | Bytes to copy. Must be `> 0` and `<= 815104`. |
| image_crc32 | u32 | CRC-32 of those bytes (IEEE). |
| image_sha256 | 32 | SHA-256 of those bytes. |
| version | 32 | NUL-padded version string, for example `rak4631-lte-0.2.0`. |
| copy_offset | u32 | Next byte offset into the app region. `0` means the copy has not started. Updated after each internal page so power loss resumes. |
| boot_attempts | u8 | Incremented when a trial image is booted. |
| max_attempts | u8 | Default `3`. |
| healthy | u8 | `1` once the app marks itself good. |
| reserved2 | u8 | `0`. |

The modem writes the inactive slot only. It does not erase the slot that holds the last healthy image. CRC and SHA are checked before `state` becomes `staged`. A size above 815104 is rejected and the header is left unchanged.

## What the bootloader does

Fork of the Adafruit nRF52 bootloader (the same family as the OTAFIX bootloader, but this fork adds an external-flash copy; it is not the OTAFIX BLE patch itself):

1. Read the control sector. If `state` is `staged` or `copying`, copy from `pending_slot` at `copy_offset` into internal flash at `0x26000 + copy_offset`. Program one page, store the new `copy_offset`, then the next page. A power cut resumes from `copy_offset`. The bootloader does not erase the whole app region before it has started reading the external slot.
2. When `copy_offset == image_size`, set `state = trial boot`, `boot_attempts = 1`, `healthy = 0`, `active_slot` still pointing at the previous image, and reset into the app.
3. On later resets, if `state` is trial and `healthy` is still 0, increment `boot_attempts`. If `boot_attempts > max_attempts`, copy the previous slot back the same way (`copy_offset` restarted at 0, `pending_slot` swapped to the old active slot) and clear the failed pending bit.
4. The app, after the radio and prefs come up and a short self-check passes, sets `healthy = 1` and `active_slot = pending_slot`, then clears `pending_slot`. That write is the only "this image is good" signal. Until then the previous image remains in the other RAK15001 slot.

The bootloader must not be updated over LTE. A bad bootloader does not have a second stage to restore it.

## Installing the bootloader once

The fork is programmed on the bench over USB or SWD, the same class of operation as OTAFIX:

- OTAFIX sources: <https://github.com/oltaco/Adafruit_nRF52_Bootloader_OTAFIX>
- Why that class of update matters: <https://blog.meshcore.io/2026/04/06/otafix-bootloader>
- MeshCore FAQ notes the same recovery model: `mc/docs/faq.md` sections 7 and 7.3

Practical sequence: SWD (or the current UF2/serial bootloader) writes the forked bootloader, then the existing app is left in place or re-flashed once over USB. Confirm the board still boots the current app with an empty RAK15001 header before any field unit leaves the bench. Field units never receive a bootloader image over the modem.

## `start update` flow

1. The worker command, or an allowlisted SMS `start update`, would ask the firmware to stage an image on the external flash. This firmware does not do that. SMS `start update` only replies `use lte update start`, which is the internal-flash path in the README. Nothing here touches SPI.
2. The future firmware checks the battery (same `lte.minv` gate), raises 3V3_S only while the SPI flash is in use, and downloads the image with the BG77 HTTPS stack into the inactive slot. The nRF52 still does not terminate TLS.
3. The firmware checks CRC-32 and SHA-256, writes size, version, and `state = staged`, `copy_offset = 0`, posts a command ack, then reboots. In SMS mode it does not need to be registered during the copy; the bootloader does not use the modem.
4. The forked bootloader copies into `0x26000` with the resume offset above. The app marks itself healthy within N boots or the previous slot is restored.

3V3_S is `WB_IO2`. Raising it also biases the RAK5860 GNSS active antenna. The copy should be as short as possible, and the GNSS antenna current is a reason to keep the antenna disconnected or to gate it separately if the schematic allows. Confirm that the RAK15001 on the chosen sensor slot is actually behind 3V3_S before relying on that rail. Flash standby is microamps if the part is powered only during the copy. That current was not measured here.

## Effort

| Piece | Days |
| --- | --- |
| Bootloader fork: SPI read of this layout, page copy, `copy_offset` resume, attempt counter, rollback copy | 5–8 |
| Bench bring-up of that bootloader over SWD/USB, including a forced power cut mid-copy and a forced unhealthy app | 2–3 |
| Modem download into the inactive slot, CRC/SHA, header commit, `start update` wired to the worker command | 3–5 |
| Total before a field trial | about 10–16 |

The first number is the bootloader. The download reuses the BG77 HTTP path already sketched in the repeater, but the body is a binary image and the length is far above the current 1.4 KB status POST, so it is not a small add-on.

## Bricking risks and mitigations

| Risk | What limits the damage |
| --- | --- |
| A bad bootloader image | Bench-only install (USB/SWD). Do not send a bootloader over LTE. Recovery is SWD. |
| Corrupt bytes in the RAK15001 | CRC and SHA must match before `state = staged`. The app region is not erased if they do not. |
| Power loss while the control sector is half-written | Mirror sector plus `seq`, or a single sector write that the NOR completes. The bootloader ignores a bad magic. |
| Power loss during the internal copy | Single-bank SoftDevice apps have no internal fallback. Resume from `copy_offset`. If the resume itself fails the CRC at the end, roll back to the previous slot. Do not boot a half-written app. |
| New app never marks itself healthy (crash loop, bad prefs) | After N boots (default 3) the bootloader copies the previous slot back. |
| `WB_IO2` high during the copy turns on the GNSS antenna | Keep the copy short. Confirm the rail on the schematic. The repeater build holds `WB_IO2` low outside this future path. |
| SPI conflict with another sensor on the same bus | This env already compiles GPS out. Do not share the bus with a part that is chip-selected during the copy. |
| Image larger than 815104 bytes | Reject before commit. |
| Updating the bootloader from the field | Out of scope. Not supported. |

## What this document does not recommend

No second radio, no ESP32, and no phone app in the field path. The stock MeshCore `startOTAUpdate()` BLE DFU peripheral is unchanged and is not the update mechanism described here.
