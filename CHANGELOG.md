# Changelog

MeshCore RAK LTE Repeater firmware (`RAK_4631_repeater_lte`). Newest first.
`seq` is the OTA downgrade counter: a repeater only installs a manifest whose `seq` is higher than its own.

## [1.0.0] - 2026-12-19 (Stable 1, seq 3952)

First stable release (Stable 1) of MeshCore RAK LTE Repeater firmware, promoted from 1.0.0-beta.9. It has the same firmware features as beta.9, with the version set to `1.0.0` and `seq 3952`, so a repeater on beta.9 (`seq 3951`) can move to Stable 1 over LTE.

### Highlights
- **Signed LTE OTA with `RKD1` streaming binary delta patches:** the manifest is signed with the production key and checked against the built-in public key. A repeater running exactly the previous release can download a small `RKD1` delta instead of the full image. Stable 1 ships a `1.0.0-beta.9 -> 1.0.0` delta patch, and the manifest carries the delta fields signed by `delta_sig=`. If no delta matches or the patch fails, the repeater falls back to the full signed `.bin`, and the rebuilt image still passes the full SHA-256, CRC and pre-flash checks.
- **Encrypted binary UDP check-ins** via `udp.mesh-utility.org:443` (AES-128-GCM), about 50x smaller than HTTPS, with per-device replay protection and automatic HTTPS fallback. Also includes the compact v2 check-in, single-request inline commands and inline sensor reporting.
- **Remote Beta/Stable OTA channel switching:** the LTE portal can send `cli set lte.ota.channel beta` or `cli set lte.ota.channel stable` (exact values only). `set lte.ota.url` and `set lte.ota.pubkey` stay blocked from the portal.
- **BME280 and INA219 telemetry:** optional BME280 environment readings (temperature, humidity, pressure) and INA219 solar panel voltage and current are reported with the repeater's telemetry and check-ins.
- **Admin-only LTE telemetry** (signal, modem state, check-in age, failures, exact GPS) for a logged-in mesh admin.

### Upgrading
- Repeaters on 1.0.0-beta.9 can switch to the Stable channel from the LTE portal and update with the binary delta patch. Repeaters on beta.8 should install beta.9 first.
- **Upgrading from dev-signed betas (`err sig`):** if an OTA update fails with `err sig`, the repeater's OTA signing key does not match the release signature (for example, a dev-key override is still set). Run `set lte.ota.pubkey default` over the MeshCore admin CLI or USB serial to restore the built-in production signing key, then retry the update.

## [1.0.0-beta.9] - 2026-12-19 (seq 3951)

### Added
- **Remote OTA channel switch from the LTE portal:** the portal can now send `cli set lte.ota.channel beta` and `cli set lte.ota.channel stable`. Only the exact values `beta` and `stable` are accepted; URLs and any other value are refused. `cli get lte.ota.channel` was already allowed.
- `set lte.ota.url` and `set lte.ota.pubkey` stay blocked from the portal (USB serial or logged-in mesh admin only). Signed firmware is still required on both channels.
- Optional pinned OTA sequence (`variants/rak4631/ota_seq`), read by `build_id.py` and the release workflow. beta.9 uses `seq 3951`, so it is newer than beta.8 (`seq 3950`) and older than Stable 1 `v1.0.0` (`seq 3952`). A repeater on beta.9 can therefore move to Stable 1 later without a forced downgrade.

### Notes
- Repeaters on beta.8 need this beta.9 update before the portal can switch their channel. Until then the channel can be switched over USB serial or by a logged-in mesh admin.
- **Upgrading from dev-signed betas (`err sig`):** if an OTA update fails with `err sig`, the repeater's OTA signing key does not match the release signature (for example, a dev-key override is still set). Run `set lte.ota.pubkey default` over the MeshCore admin CLI or USB serial to restore the built-in production signing key, then retry the update.

## [1.0.0-beta.8] - 2026-12-19 (seq 3950)

- **Binary delta OTA patches (`RKD1` streaming format):** a repeater on exactly the previous release can download a small delta instead of the full image (beta.7 -> beta.8 patch: 32,989 bytes vs 688,204 bytes, 95.2% less).
- **Dual-signed manifest:** existing `sig=` unchanged, plus optional delta fields signed by `delta_sig=`. Older firmware (beta.5 - beta.7) ignores the new fields and uses the full `.bin`.
- **Automatic full-image fallback** if no delta matches or the patch fails. The rebuilt image still passes the full SHA-256, CRC and pre-flash checks.
- USB and web flasher packages unchanged.

## [1.0.0-beta.7] - 2026-12-19 (seq 3949)

- **Encrypted binary UDP check-ins** (`udp.mesh-utility.org:443`, AES-128-GCM), about 50x smaller than HTTPS, with per-device replay protection.
- Per-device UDP keys derived from the existing device token; existing repeaters auto-provision on their next check-in.
- **Automatic HTTPS fallback** on UDP timeout or error. Enrollment and OTA downloads stay on HTTPS.
- Mesh CLI toggle `get/set lte.udp on|off` (default on).
- Network DNS only (no public DNS fallback, no cached IP).
