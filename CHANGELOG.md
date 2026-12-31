# Changelog

MeshCore RAK LTE Repeater firmware (`RAK_4631_repeater_lte`). Newest first.
`seq` is the OTA downgrade counter: a repeater only installs a manifest whose `seq` is higher than its own.

## [1.0.1-beta.3] - 2026-12-30 (seq 3956, local build, not released)

Beta after Stable 2 (1.0.1). Built on `multi-delta-ota` (7cff9406), so it includes the multi-delta LTE OTA work below. `seq 3956` is higher than Stable 2 (`seq 3955`) and 1.0.1-beta.2 (`seq 3954`), so repeaters on either can install it over LTE. Not tagged, signed, released or flashed.

### Added
- **APN auto-detect (`set lte.apn auto`):** when `lte.apn` is `auto` or unset/blank, the repeater reads the SIM ICCID (already read with `AT+QCCID`) and picks the APN from the issuer prefix (`ApnAuto.h`):

  | ICCID prefix | Issuer | APN |
  | --- | --- | --- |
  | `898822` | 1NCE (issuer 228) | `sensor.net` |
  | `898828` | 1NCE (issuer 280) | `sensor.net` |
  | `8944` | Hologram Global-1 (G1) | `hologram` |
  | `8935` | Hologram Global-2 (G2) | `hologram` |
  | `894642` | Hologram Global-3 (G3) | `hologram` |
  | anything else, or ICCID not read | unknown | empty APN: the network assigns one (visible in `AT+CGCONTRDP`) |

  `auto` is the default only for fresh installs or configs with no saved APN. A repeater that already saved the old default `hologram` now uses auto-detect; a Hologram SIM still gets `hologram`. Any other saved APN is kept as a manual override. `set lte.apn <preset|apn>` is otherwise manual and wins; `set lte.apn hologram` stores the old default and therefore also uses auto-detect. `set lte.apn auto` (or a blank value) returns to auto. The USB `lte status` dump adds a line `apn: <apn>  src=manual|iccid|network  set=<saved>`; with `src=network` it shows the APN the network assigned, taken from the `CGCONTRDP` reply that DNS already fetches (no extra AT command, DNS handling unchanged). The HTTPS fallback check-in carries a compact `"apn":"<source>"` on the first successful check-in after boot and whenever the source changes. The UDP check-in does not carry it yet: the UDP bridge rejects unknown tagged fields, so adding one needs a bridge update first.
- **Multi-delta LTE OTA (folded in from `multi-delta-ota`):** a repeater can now choose a delta patch for its own running image from several bases. The release pipeline publishes a second manifest, `rak-lte.v2.manifest`, next to the legacy `rak-lte.manifest`. It repeats the legacy manifest and adds up to three extra delta entries, `d2_*`, `d3_*` and `d4_*` (at most 4 deltas in total). Each extra entry is signed separately (`d<n>_sig=`) over `rak-lte-ota-delta-v2`, which binds the entry index, the base size and SHA-256, the patch size and SHA-256, and the locator. `d<n>_url` is a bare `.delta` file name, resolved next to the manifest, or a full https URL.
- The new firmware requests `rak-lte.v2.manifest` from the same channel folder (or next to a custom `lte.ota.url` that ends in `/rak-lte.manifest`). If that file is missing or fails to download, parse or verify, it falls back to the legacy `rak-lte.manifest`. It hashes the running image against each candidate base, uses the first entry whose base matches and whose signature verifies, and otherwise downloads the full signed `.bin`. `lte update status` still reports `delta <patch>B`, `full`, or `full (fb: <reason>)` (`base mismatch`, `delta sig`).
- The manifest size limit for this firmware is raised from 1024 to 2048 bytes. The shared response and scratch buffers already hold that much, so no buffer grows.
- **Legacy compatibility:** firmware up to and including 1.0.1 rejects a manifest of 1025 bytes or more and reads only the legacy `delta_*` block. Those units keep fetching `rak-lte.manifest`, which stays under 1025 bytes and keeps the same format. On the stable channel its legacy delta is aimed at the latest stable release; on the beta channel it is aimed at the previous published release.
- **Pipeline:** `tools/rak-lte/delta-bases.py` picks the delta bases. The default is the previous published release plus the latest stable, deduplicated, and the `delta_bases` workflow input can override it. `make-ota-manifest.py` gains `--extra-delta PATCH,BASE,URL_OR_FILE` and `--v2-out`, signs each extra entry, refuses a legacy manifest of 1025 bytes or more, and drops trailing extra entries if the v2 manifest would exceed 2048 bytes. `--verify` also checks the extra entry signatures. Signing stays in GitHub Actions. The rolling `beta` and `stable` releases also get `rak-lte.v2.manifest`.
- Published `v1.0.1` and the current rolling manifests are unchanged. Multi-delta support starts with the next firmware release, and repeaters get it only after they install that firmware.

### Fixed
- **`1nce` APN preset:** `set lte.apn 1nce` now maps to `sensor.net` (1NCE Platform 2.0 default) instead of `iot.1nce.net`. A repeater that already saved `iot.1nce.net` keeps it until changed.

### Changed
- **SIM diagnostic check-in fields once per problem:** `qi`, `ag`/`ago`, `sf` and `fl`/`flap` are sent while a SIM problem is open (CME 13/14 episode, or SIM not ready / not inserted / PIN / PUK) and once more on the first successful check-in after it clears. Later check-ins on the same boot leave them out until a new SIM problem happens. This applies to both the UDP check-in and the HTTPS fallback, including UDP full resyncs.

## [1.0.1] - 2026-12-25 (Stable 2, seq 3955)

Second stable release (Stable 2) of MeshCore RAK LTE Repeater firmware, promoted from 1.0.1-beta.2. It has the same firmware as beta.2, with the version set to `1.0.1` and `seq 3955`, so a repeater on Stable 1 (`seq 3952`), 1.0.1-beta.1 (`seq 3953`) or 1.0.1-beta.2 (`seq 3954`) can move to Stable 2 over LTE.

### Highlights
- **Compact UDP check-ins (UDP Protocol v2):** routine check-ins are packed tightly, with roughly 30x less data than the earlier HTTPS check-ins, about 0.85 MB/month on the bench.
  - 1-byte shared carrier ID table (Verizon Wireless, T-Mobile, AT&T, US Cellular, Dish, Rogers, Bell, Telus) with `0xFF` + 3-byte numeric MCC-MNC fallback (`0xFE` string fallback), sent only on boot or when changed.
  - Binary fixed-point sensor encoding (`UDP_TAG_SN_BIN = 9`), replacing ~136 B JSON with 26 B full (8 sensors) or 8 B delta (2 changed sensors).
  - Delta / changed-only telemetry (`UDP_FLAG_DELTA = 0x02`) with `u16` uptime delta, 1-byte offset RSRP (`rp + 140`), and change thresholds for battery, RF, location, OTA status, and sensors, plus automatic full resync every 16 check-ins (4 h).
  - Compact v2 downlink reply (`udpParseRespV2`, 1 B plaintext / 29 B datagram when idle) carrying optional `latest_ota_seq` so daily 24 h HTTPS GitHub manifest checks are skipped while UDP v2 is healthy.
  - Alternate UDP port retry (`LTE_UDP_ALT_PORT = 4500`) and UDP-only policy for routine check-ins, falling back to HTTPS only after 4 consecutive UDP failures.
- **UDP check-in sensor length bug fixed (`UdpProto.cpp`):** `udpCiAddTagLongStr()` wrote the 2-byte big-endian length for `UDP_TAG_SN` and omitted `e->len += 2;` before `memcpy()`, overwriting the length with `{"` (31,522 B). Every UDP check-in from repeaters with attached sensors failed `DecodeCheckin` on the bridge (`OpError / StBadBody`) and silently fell back to full HTTPS (~8–10 KB per 15-min check-in, ~25.8 MB/month).
- **Delta OTA:** signed `RKD1` binary delta patches continue from Stable 1. After an LTE OTA reboot, `lte update status` now says how the image was obtained: `flash ok <size>B delta <patch>B` when a delta patch was applied, `flash ok <size>B full` when the full image was downloaded and no delta was offered, or `flash ok <size>B full (fb: <reason>)` when a delta was offered or tried and the repeater fell back to the full image (for example `base mismatch`, `delta sig`, `delta sha`, `rebuilt sha`). Stable 2 ships a signed `1.0.1-beta.2 -> 1.0.1` delta patch. A repeater on Stable 1 (`1.0.0`) does not match that delta base, so it downloads the full signed `.bin`, and the image still passes the full SHA-256, CRC and pre-flash checks.
- **GPS location settings:** `lte.gps.mesh` (`coarse` or `off`) and `lte.gps.grid` (grid size in metres) control the location shared in mesh adverts, and `lte gps auto` takes one automatic location now. These settings are unchanged from Stable 1; use `set lte.gps.mesh`, `set lte.gps.grid` and `lte gps auto`.
- **APN preset selector (`set lte.apn`):** case-insensitive short presets `1nce` (`iot.1nce.net`), `simbase` (`simbase`), and `hologram` (`hologram`) alongside full APN strings, custom APNs, and blank-to-clear. Default stays `hologram`.
- **MeshCore Open telemetry profile:** `telemetry/mesh-utility.rak-lte-repeater.json` and a README section describing the repeater's telemetry fields.

### Upgrading
- Repeaters on the Stable channel can update to Stable 2 over LTE. Repeaters on 1.0.1-beta.2 can use the binary delta patch; repeaters on Stable 1 download the full signed image.
- **Upgrading from dev-signed betas (`err sig`):** if an OTA update fails with `err sig`, the repeater's OTA signing key does not match the release signature (for example, a dev-key override is still set). Run `set lte.ota.pubkey default` over the MeshCore admin CLI or USB serial to restore the built-in production signing key, then retry the update.

## [1.0.1-beta.2] - 2026-12-24 (seq 3954)

### Fixed
- **UDP check-in sensor length bug (`UdpProto.cpp`):** `udpCiAddTagLongStr()` wrote the 2-byte big-endian length for `UDP_TAG_SN` and omitted `e->len += 2;` before `memcpy()`, overwriting the length with `{"` (31,522 B). Every UDP check-in from repeaters with attached sensors failed `DecodeCheckin` on the bridge (`OpError / StBadBody`) and silently fell back to full HTTPS (~8–10 KB per 15-min check-in, ~25.8 MB/month).

### Added
- **UDP Protocol v2 (`UdpProto.h`, `UdpProto.cpp`, `LteCheckin.cpp`):**
  - 1-byte shared carrier ID table (Verizon Wireless, T-Mobile, AT&T, US Cellular, Dish, Rogers, Bell, Telus) with `0xFF` + 3-byte numeric MCC-MNC fallback (`0xFE` string fallback), sent only on boot or when changed.
  - Binary fixed-point sensor encoding (`UDP_TAG_SN_BIN = 9`), replacing ~136 B JSON with 26 B full (8 sensors) or 8 B delta (2 changed sensors).
  - Delta / changed-only telemetry (`UDP_FLAG_DELTA = 0x02`) with `u16` uptime delta, 1-byte offset RSRP (`rp + 140`), and change thresholds for battery, RF, location, OTA status, and sensors, plus automatic full resync every 16 check-ins (4 h).
  - Compact v2 downlink reply (`udpParseRespV2`, 1 B plaintext / 29 B datagram when idle) carrying optional `latest_ota_seq` so daily 24 h HTTPS GitHub manifest checks are skipped while UDP v2 is healthy.
  - Alternate UDP port retry (`LTE_UDP_ALT_PORT = 4500`) and UDP-only policy for routine check-ins, falling back to HTTPS only after 4 consecutive UDP failures.

## [1.0.1-beta.1] - 2026-12-19 (seq 3953)

First beta after Stable 1. The version is `1.0.1-beta.1` (not `1.0.0-beta.10`) so it sorts above `1.0.0` by semver: the release workflow then builds the delta patch from Stable 1 (`v1.0.0`), and the web flasher lists it as newer. `seq 3953` is higher than Stable 1 (`seq 3952`), so repeaters on 1.0.0 or beta.9 are offered this update on the Beta channel.

### Added
- **Delta vs full result in `lte update status`:** after an LTE OTA reboot, the `flash` field now says how the image was obtained: `flash ok 688204B delta <patch>B` when an `RKD1` delta patch was applied, `flash ok 688204B full` when the full image was downloaded and no delta was offered, or `flash ok 688204B full (fb: <reason>)` when a delta was offered or tried and the repeater fell back to the full image (for example `base mismatch`, `delta sig`, `delta sha`, `rebuilt sha`). The result is saved in LittleFS just before flashing and read once on the next boot. Updates installed by older firmware (1.0.0 and earlier) still show the plain `flash ok <size>B`.

### Notes
- Checked the Stable 1 delta path: the published `1.0.0-beta.9 -> 1.0.0` patch (9,139 B) rebuilds the 1.0.0 image exactly, and the Stable 1 manifest `sig=` and `delta_sig=` both verify with the built-in production key. No delta bug was found in the firmware.
- An LTE OTA takes about 6.5 minutes even with a small delta, because most of the time is not the download: manifest and patch fetches from GitHub (DNS, TLS and redirects), hashing the running image, writing the rebuilt ~688 KB image into modem storage in 1 KB pieces, the verify pass that reads it back (~1 min), and the flash dry-run, erase and write plus reboot and re-registration (~2.5 min).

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
