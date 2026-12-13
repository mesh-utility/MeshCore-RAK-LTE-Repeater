# RAK4631 + RAK5860 LTE repeater (bench UF2)

MeshCore repeater with a Quectel BG77 (RAK5860) check-in path, on upstream **v1.19.0** (`a2921870`, tags `repeater-v1.19.0` / `companion-v1.19.0`). **Compiling + drag-and-drop UF2 only.** Nothing here was flashed or measured on the bench yet. No dashboard worker calls were made.

`ver` and `lte ver` report firmware `v1.19.0`. This env appends the fork build id (`git rev-parse --short=8 HEAD`, plus `-dirty` when tracked files are modified).

**TLS cert check is OFF (seclevel 0) on this bench build.** The modem will complete TLS with any peer. Fine against a known host tonight. Not a permanent field setting.

Hardware: RAK4631 (nRF52840 + SX1262) on RAK19007, RAK5860 in the IO slot, 1S Li-ion. Hologram APN default is `hologram`. SIM is not required for `lte test`.

UF2: `release-files/RAK4631_repeater_lte_bench-<sha>.uf2` (built from env `RAK_4631_repeater_lte`). Stock `RAK_4631_repeater` is unchanged.

## Power

The LTE env adds `-D NRF52_POWER_MANAGEMENT` (RAK4631 already has `PWRMGT_*`, the 3300 mV boot lock, LPCOMP wake, and `RAK4631Board::initiateShutdown`) and `-D POWERSAVING_DEFAULT_ON`.

| Command | Reply |
| --- | --- |
| `get pwrmgt.support` | `> supported` |
| `get pwrmgt.source` | `> external` when VBUS is present, otherwise `> battery` |
| `get pwrmgt.bootmv` | `> <n> mV` (the boot ADC sample; boot lock is 3300 mV) |

Powersaving defaults on in the `MyMesh` constructor, before prefs load, so a saved `pwr_sav_en` still wins. With powersaving on, `board.sleep()` runs only when the mesh has nothing outbound and `lteCheckinActive()` is false. That is false in periodic idle with the modem off. OTA counts as active only while a job is running (`lteOtaBusy()`). The modem-on hold after a serial `lte ufs put` also stays awake, because the BG77 is still up.

`initiateShutdown` (boot lock, low battery, or user power-off) calls `lteCheckinShutdownModem()` before the existing LoRa power-off and `SYSTEMOFF`. If the driver says the modem is on, it sends `AT+QPOWD=1` and waits up to 3 s for `POWERED DOWN`. If that does not confirm power-down, it runs the BG77Modem PWRKEY off pulse on WIS_PWRKEY (WB_IO1 / P0.17, high for 1000 ms, then low). A modem the driver already considers off is not pulsed: a high pulse would turn the BG77 back on. Then WB_IO2 / P1.02 (3V3_S) is driven low.

---

## Bench night

### 1. Flash (double-tap UF2)

1. Battery connected (RAK5860 datasheet: USB alone is not enough for the modem). LTE and GNSS antennas on the RAK5860 U.FL connectors if you will attach or run GPS.
2. Double-tap **Reset** on the RAK19007. A `RAK4631` USB drive appears.
3. Copy the UF2 onto that drive. The board reboots itself.
4. Serial console: `/dev/ttyACM0`, 115200 8N1, MeshCore CLI. Lines echo; replies are `  -> ...`.

### 2. First-boot MeshCore (US narrow)

Commands are from this fork (`CommonCLI.cpp` / `CommonRadioPrefs.cpp` / `MyMesh.cpp`). Radio change needs a reboot.

```
set name RAK-LTE-bench
password <admin-password>
set radio 910.525,62.5,7,5
```

Expected: `  -> OK - reboot to apply` after `set radio`. Then:

```
reboot
```

After reboot:

```
get radio
get name
advert
```

`advert` replies `OK - Advert sent`. Confirm the mesh with `neighbors` (up to 8 recent `{pubkey-prefix}:{timestamp}:{snr*4}`). `discover.neighbors` sends a zero-hop discover.

Optional: `set lat` / `set lon`, `set tx <dbm>`. Region table (`region …`) is in this fork and is not required to repeat.

### 3. LTE with no SIM (expected tonight)

Boot (USB serial) includes:

```
lte: check-in armed
lte: TLS cert check OFF (bench)
lte: not configured (set lte.url/id/token); modem stays off
```

The periodic check-in **does not power the modem** until `set lte.url`, `set lte.id`, and `set lte.token` are all real (not the placeholders `https://worker.example` / `device-id` / `REPLACE_WITH_DEVICE_KEY`).

```
lte help
lte status
get lte
get lte.token
get lte.apn
get lte.interval
get lte.mode
lte test
```

`get lte.token` prints `(none)` if empty or still the `REPLACE` placeholder, otherwise `set`, plus ` ...` and the last 4 characters when the token is at least 12 characters. Never the token. `get lte.sms.pass` prints `set` or `(none)`.

`lte test` replies immediately:

```
  -> OK started - read result: lte last
```

Then, line by line on this console (mesh keeps running):

```
lte test: power on
lte: RDY
> AT
OK
> ATI
…
> AT+QGMR
…
> AT+GSN
<15-digit IMEI>
> AT+CPIN?
+CME ERROR: 10
SIM missing (expected tonight)
> AT+CSQ
…
> AT+QCSQ
…
> AT+QCFG="iotopmode"
…
> AT+QCFG="band"
…
> AT+QCFG="nwscanseq"
…
> AT+CFUN?
…
lte: modem off
lte test: PASS AT=yes IMEI=<imei> FW=<rev>
```

If there is no `RDY` within ~25 s the firmware still tries `AT` (`lte: no RDY (trying AT)`). If the modem never answers: `lte test: FAIL AT=no …` and `lte last` shows `test: FAIL AT=no`. If shutdown needed the PWRKEY off pulse: `lte: modem off (forced)`. On success, `lte last` is `test: PASS IMEI=<imei> FW=<rev>` plus one entry per step.

Optional RF scan (needs LTE antenna; can take minutes; no-SIM may error — print whatever comes back):

```
lte test scan
```

GNSS (needs GNSS antenna on the RAK5860 GNSS U.FL, open sky; drives `WB_IO2` / 3V3_S high, then low again). Cold start is 5 minutes:

```
lte gps
```

Reply: `OK started (up to 5 min) - read: lte last`. After the modem is up the firmware waits 4 s, then sends `AT+CMEE=2`, `AT+QGPSCFG="outport","none"`, `AT+QGPSCFG="priority",0`, and `AT+QGPS=1` (up to 5 tries, 3 s apart; CME 504 / "session ongoing" / "already" counts as already on). It polls `AT+QGPSLOC=2` every 5 s. CME 516 ("not fixed") is not a failure. CME 505 restarts `AT+QGPS=1` without resetting the 5 min timer. Then `AT+QGPSEND` and IO2 low. Read the fix with `lte last`. Abort any time:

```
lte abort
```

Raw AT (modem stays on 120 s idle, then powers off). `lte off` powers off immediately.

```
lte at AT
lte at ATI
lte at! 30 AT+CSQ
lte timeout 10
lte idle 120
lte off
```

When you have a Hologram SIM and a worker:

```
set lte.url https://<worker-origin>
set lte.id <device-id>
set lte.token <ingest-key>
set lte.apn hologram
set lte.interval 3600
lte checkin
```

`set lte.mode sms` is **Err** on this image (`Err - sms disabled (build without LTE_SMS_ENABLE)`). Periodic is the default.

### 4. How to tell the repeater works

- `advert` succeeds and a phone/companion on 910.525 / 62.5 / SF7 / CR5 hears it.
- `neighbors` lists nearby nodes after they advert.
- LoRa still repeats while `lte test` / `lte gps` is running.
- With no token configured, `lte status` shows `configured: no` and the modem stays off.

### Remaining risks (tonight)

- **TLS cert check OFF (bench).**
- PWRKEY / UART / IO2 are documented; RI polarity and WIS_DISABLE function are not continuity-checked.
- `RDY` may appear on USB and not UART on some BG77 firmware; the test still tries `AT`.
- No SIM: attach, HTTP, and `lte checkin` cannot succeed. `lte test` should still talk to the modem.
- USB power is not enough for the RAK5860 (datasheet). Use the battery.
- Single-bank app flash. OTA is in this UF2 (no extra flash chip). See [Firmware OTA](#firmware-ota-no-extra-flash) and [OTA-OPTIONS.md](OTA-OPTIONS.md).

---

## Defaults (this UF2)

| Item | Value |
| --- | --- |
| Mode | `periodic` (modem off between check-ins) |
| Interval | 3600 s (CLI `set lte.interval`, 60–604800) |
| APN | `hologram` |
| URL / id / token | placeholders → **not configured**, modem stays off |
| Low-battery skip | `lte.minv` 3400 mV (check-in and every GPS run) |
| GPS auto-location | on, interval 12 h, move 200 m, mesh coarse, grid 1000 m. Boot 300 s, periodic 120 s |
| Failure backoff | 5 min, 10, 20, 40 … cap at interval; reset on success |
| Per-attempt cap | 180 s, then `AT+QPOWD` / `POWERED DOWN`, else PWRKEY off pulse |
| SMS / eDRX | compiled out unless `-DLTE_SMS_ENABLE=1` (not shipped) |
| TLS | `AT+QSSLCFG="seclevel",1,0` — **OFF (bench)** |

---

## CLI (LTE)

Works on USB serial and remote admin (`MyMesh::handleCommand`). Every reply is one line, at most 159 characters. USB serial still prints the long `lte status` / `lte help` dumps and the live AT trace. Mesh and dashboard `cli` jobs get only the short reply; read details with `lte last`.

| Command | Effect |
| --- | --- |
| `lte` / `lte help` / `lte help 2` / `lte help 3` | Short command pages (serial also prints the full list). Page 3 is OTA and UFS |
| `lte status` | One line: `mode=… int=… cfg=… modem=… run=… last=… fails=… csq=… batt=…`. `run` is `-`, `test`, `gps`, `at`, `checkin`, `ota`, `hold`, or `shutdown` |
| `lte test` / `lte test scan` | Non-blocking self-test; scan adds `AT+COPS=?` (~180 s). Reply `OK started - read result: lte last` |
| `lte gps` | GNSS bench poll up to 5 min; IO2 high then low. Any fix. Reply `OK started (up to 5 min) - read: lte last` |
| `lte gps auto` | One auto-location run now (300 s, HDOP≤5 and sats≥4, same apply rules as periodic). Reply `OK started (up to 5 min) - read: lte last` |
| `lte at <cmd>` | Raw AT; 10 s timeout; idle 120 s then off. Reply `OK sent - read: lte last` |
| `lte at! <sec> <cmd>` | Same, timeout 1–180 s |
| `lte timeout <sec>` | Default AT timeout |
| `lte idle <sec>` | AT-session idle 10–600 s |
| `lte off` / `lte abort` | Power off now / stop test or check-in and power off (`gps: aborted` in `lte last`) |
| `lte checkin` | Queue HTTPS check-in (refused if not configured or busy) |
| `lte last [n]` | Page n of the last test / gps / at / user check-in (RAM only, 2048-byte body) |
| `lte ver` | `ver v1.19.0 build <id> board RAK_4631_repeater_lte ota=1` |
| `get lte` / `get lte.*` / `set lte.*` | Prefs in `/lte.cfg`. Token and SMS pass never echoed |
| `get/set lte.gps` | `on` or `off`, default on. Independent of `lte.mode` |
| `get/set lte.gps.interval` | Hours 0..168, default 12. `0` = boot fix only |
| `get/set lte.gps.move` | Metres 10..20000, default 200. Periodic/locate accept if the exact fix moved farther, or if no exact fix is stored |
| `get/set lte.gps.mesh` | `off` or `coarse`, default `coarse`. `coarse` publishes a grid cell on the mesh. `off` never writes node lat/lon |
| `get/set lte.gps.grid` | Cell size in metres, 100..50000, default 1000. `Err - 100..50000` |
| `get lte.gps.last` | Last auto-location summary (RAM). Exact on USB serial, LTE check-in/dashboard jobs, and an authenticated mesh admin login. Adverts stay coarse grid or off. Guests and read-only never get the exact fix. `set` is `Err - read only` |
| `set lte.ota.url <https>` / `get lte.ota.url` | Manifest URL. Empty set clears it. `get` prints `(empty)` when unset. `Err - https only` otherwise |
| `set lte.ota.minv <mV>` / `get lte.ota.minv` | OTA battery gate, default 3900, range 3300..4300 (`Err - 3300..4300`) |
| `set lte.ota.pubkey <64 hex>` / `get lte.ota.pubkey` | Ed25519 public key, stored in `/lte.cfg` as `ota_pub`. `set lte.ota.pubkey -` or `none` clears it. `get` prints `(none)` or `ed25519 a1b2c3d4...` (first 8 hex digits only). Bad length: `Err - 64 hex chars` |
| `lte update check` | `OK checking - read: lte update status`, or `Err - set lte.ota.pubkey`, `Err - lte busy`, `Err - set lte.ota.url first`, `Err - uicr bootloader`, `Err - acl locks app flash`, `Err - bootloader locks settings; flash once by UF2 to enable OTA` |
| `lte update start` | `OK started - read: lte update status`. Also `Err - set lte.ota.pubkey` and `Err - batt 3712mV < 3900` when the last sample is already low |
| `lte update local [sha256] [ufs-name]` | Serial-only bench flash of an existing UFS file. Skips the signature (no manifest). Remote admin gets `Err - serial only`. Same battery and preflight replies. `Err - sha256` if the hex is not 64 digits |
| `lte update status` | One line ending in `pub=set` or `pub=none`: `idle \| none \| last flash: none \| pub=none` or `done \| update: available … \| ver size \| last flash: ok … \| pub=set` |
| `lte update abort` | `OK - aborting` before the flasher. `Err - nothing running` when idle |
| `lte update clear` | Deletes `UFS:ota.bin` and `UFS:ota.sha`. `OK - read: lte update status` |
| `lte ufs put <name> <size>` | Serial only (`Err - serial only` on the mesh). Prints `ufs: CONNECT` or `ufs: CONNECT noack`, then `ufs: done <size> <xor16hex>` |
| `lte ufs ls` / `lte ufs rm <name>` | Serial only. `ls` reply `OK - read: lte last`. `rm` reply `OK - read: lte update status` |

## Remote (mesh) admin CLI

Admin text over the mesh, and a dashboard `cli` job, both get a single-line reply. A non-admin mesh sender gets `Err - admin only` for `lte`, `get lte`, and `set lte.` commands.

| Command | Reply |
| --- | --- |
| `lte` / `lte help` | `lte: status test[ scan] gps[ auto] at <c> at! <s> <c> off abort checkin last [n] ver help 2\|3` |
| `lte help 3` | `update check\|start\|status\|abort\|clear\|local [sha] [name] \| ufs put <n> <sz>\|ls\|rm \| get/set lte.ota.url minv pubkey` |
| `lte help 2` | `set/get lte.url id token apn interval minv mode sms.allow sms.pass gps[.int .move .mesh .grid .last] \| timeout <s> \| idle <s>` |
| `lte status` | `mode=periodic int=3600 cfg=no modem=off run=- last=none fails=0 csq=99 batt=4012mV` (`run` is `-`, `test`, `gps`, `at`, `checkin`, `ota`, `hold`, or `shutdown`) |
| `get lte.ota.pubkey` | `(none)` or `ed25519` plus the first 8 hex digits and `...`. The full key is never in a reply |
| `lte test` / `lte test scan` | `OK started - read result: lte last`, or `Err - lte busy` |
| `lte gps` | `OK started (up to 5 min) - read: lte last` |
| `lte gps auto` | `OK started (up to 5 min) - read: lte last`, or `Err - lte busy` / `Err - low battery` |
| `lte at <c>` / `lte at! <s> <c>` | `OK sent - read: lte last` (also when an AT session is already open) |
| `lte off` / `lte abort` / `lte checkin` / `lte timeout` / `lte idle` | Short `OK` or the same error as on USB |
| unknown `lte …` | `Err - unknown, try: lte help` |
| `lte last` / `lte last <n>` | `[n/m]` plus 140 characters of `head \| body` (reply at most 159). Nothing yet: `(no result yet)`. Bad page: `Err - page 1..m` |
| `lte ver` | `ver v1.19.0 build <sha> board RAK_4631_repeater_lte ota=1` (`-dirty` when the tree is dirty). `ota=1` on this image |
| `get lte.token` | `(none)` if empty or the `REPLACE` placeholder; otherwise `set`, and ` ...` plus the last 4 characters when the token is at least 12 characters. The token is never sent. |
| `get lte.sms.pass` | `set` or `(none)` |

`lte last` is RAM only (lost on reboot). The head is one line; the body is 2048 bytes, entries separated by ` | `. It records `lte test` (one entry per AT step), `lte gps` (searching / fix / no fix / QGPS failure, 5 min), the latest `lte at` reply, and a user `lte checkin` (`checkin: ok` or `checkin: FAIL …`). Periodic check-ins do not overwrite it. `lte abort` sets `<kind>: aborted`. The copy stored for the mesh is coarse: a GPS fix head uses the cell center, and a raw `+QGPSLOC` line is replaced with `+QGPSLOC: (exact position is serial/LTE only)`. USB serial, a dashboard `cli` job, and an authenticated mesh admin read a separate exact copy. Guests and read-only never see it. Adverts stay on the coarse grid (or off).

Long AT replies are stored compactly: the echoed command line and a bare `OK` are dropped, and repeated whitespace is collapsed. A long `AT+QCFG="band"` hex mask is kept whole, then `lte last` pages it at 140 characters per page. Each page is still at most 159 characters (`[16/16] ` plus 140 is 148).

`lte ver` (serial and remote admin) prints one line: `ver <firmware> build <id> board RAK_4631_repeater_lte ota=1`. The firmware field is upstream `v1.19.0`. The same id is appended to the repeater `ver` reply when it fits, for example `v1.19.0 (Build: Dec  9 2026) build a2921870`. Images built without `FORK_BUILD_ID` keep the stock `ver` line. The id is `git rev-parse --short=8 HEAD`, plus `-dirty` when `git status --porcelain` reports a tracked change, or `unknown` if git fails.

---

## Location

BG77 GNSS (`AT+QGPS`) shares the modem with LTE. GPS and HTTPS never overlap: one phase machine, `AT+QGPSEND` then the same `QPOWD` / PWRKEY shutdown as check-in. `lte status` `run=` is `gps` during an auto run. A check-in that becomes due while GPS is running waits until Idle.

The exact fix never goes out in mesh adverts. It lives in an LTE-only store (`fix_lat` / `fix_lon` in `/lte.cfg`, six decimal places, written when a new exact fix is accepted). Check-in JSON, USB serial, a dashboard `cli` job, and an authenticated mesh admin login may show it. Mesh adverts and `get lat` / `get lon` only ever see a coarse cell or a location the owner typed with `set lat` / `set lon`. Guest, read-only, and read-write telemetry stay on that coarse node location. An admin `GET_TELEMETRY` reply can add the cached exact fix on channel 115 (below). The subscription push does not.

### Coarse grid

`lte.gps.mesh` defaults to `coarse`. `off` never calls the location hook, so node lat/lon and the advert stay as they are (including a hand-typed pin).

`coarse` snaps the exact fix to the center of a fixed grid. There is no random offset. `lat` step is `grid_m / 111320` degrees. Longitude step is that step divided by `max(cos(snapped latitude), 0.01)`, so it is the same for every point in one latitude row and it stays finite at the poles. Latitude is clamped to ±90 and longitude is wrapped into ±180. Every fix inside one cell produces the same coarse point, so averaging repeated mesh adverts does not recover the exact position.

The movement check (`lte.gps.move`, boot always accepts) compares the new exact fix with the stored exact fix. On accept the exact store is updated and saved. The mesh is updated only when `lte.gps.mesh` is `coarse` and the new cell center differs from the current node location (1e-6 degrees). That save also flood-adverts once (`sendSelfAdvertisement(1500, true)`). The same cell does not save prefs and does not advert. A hand-typed `set lat` / `set lon` stays until an accepted fix whose cell center differs from that pin. A typed pin that is not already the cell center is replaced on the next accepted fix, because it is not within 1e-6 degrees of the center.

A published cell still tells the mesh which area the node is in. With the default 1000 m grid that area is about 1 km across. The advert changes only when the node enters a new cell.

### Who sees the exact fix

| Channel | Exact fix |
| --- | --- |
| Check-in JSON (`lat` / `lon` when `loc_src` is `gps`) | yes |
| USB serial, including `lte last` and `get lte.gps.last` | yes |
| Dashboard `cli` job (`lteCheckinWorkerCli`) | yes |
| Authenticated mesh admin (`lte last`, `get lte.gps.last`, `lte at`) | yes |
| `GET_TELEMETRY` from an ACL admin (`ClientInfo::isAdmin`) | yes, channel 115, when the cached exact fix is valid |
| Mesh advert, `get lat` / `get lon` | no (coarse cell or a typed location) |
| Telemetry subscription push | no |
| `GET_TELEMETRY` guest, read-only, read-write | no LTE channels (same bytes as before this block) |
| Guest / read-only / unauthenticated mesh CLI | no |

Exact for USB serial, LTE check-in/dashboard jobs, and authenticated mesh admin logins. Adverts always use the coarse grid or stay off. Guests and read-only never get the exact fix on the CLI. A non-admin mesh sender is refused with `Err - admin only`. `lte at` / `lte at!` that mention `QGPS`, `CGNSS`, or `GNSS` are allowed for serial, dashboard `cli`, and authenticated mesh admin, and rejected with `Err - position is serial/LTE only` on any other path. A last page without the exact overlay still masks `+QGPSLOC:` to `+QGPSLOC: (exact position is serial/LTE only)` and drops `lat=` / `lon=` numbers. `lte status`, `lte ver`, and help replies do not contain coordinates.

### Admin LTE telemetry

`REQ_TYPE_GET_TELEMETRY_DATA` appends the block below only when `sender->isAdmin()` is true. That is the ACL admin role. The requester's permission mask (`~payload[1]`) is not used: a guest or read-only client can set that byte to anything and still receives the stock voltage, sensor, and MCU-temperature bytes with nothing after them. Read-write is not admin. The periodic subscription push (`sensors.querySensors` in `MyMesh::loop`) does not append this block.

The values are the last cached session. A telemetry request does not power the modem, send AT, sample the battery ADC, or block. CSQ, failures, and the check-in age are RAM from this boot. Latitude and longitude are the exact store (`fix_lat` / `fix_lon`, including a fix reloaded from `/lte.cfg`). Altitude is RAM from the fix that wrote those coordinates this boot, and is 0 after reboot.

Dynamic sensor channels start at 2 and this tree's environment manager stops at 16 sensors, so they stay at or below 17. Channel 1 is the node. These channels are fixed:

| Channel | LPP type | Meaning | Units / codes |
| --- | --- | --- | --- |
| 110 | Analog Input (2) | RSSI from the last modem session | dBm, `-113 + 2×CSQ`, 0.01 resolution (integer dBm is exact). Omitted when CSQ is 99 or outside 0..31 |
| 111 | Digital Input (0) | Modem state | `0` off (driver Off, no session). `1` on (powered, no session, including OTA hold). `2` running (check-in, GNSS, test, AT, OTA, SMS listen, power-on, or shutdown, including the PWRKEY pulse while the driver still says Off) |
| 112 | Generic Sensor (100) | Seconds since the last successful check-in | unsigned seconds. Omitted until the first success this boot. Float32 encoding, exact through 2^24 s. Lost on reboot |
| 113 | Digital Input (0) | Consecutive check-in failures | count 0..250, cleared on success. RAM, this boot |
| 114 | Digital Input (0) | LTE battery-low flag | `1` when the cached millivolt sample is non-zero and below `lte.minv`, else `0`. No new ADC sample |
| 115 | GPS (136) | Exact cached GNSS fix | lat/lon in degrees at 0.0001°, altitude in metres at 0.01 m. Altitude 0 when this boot has not stored one. Omitted when the exact fix is missing or invalid. Mesh adverts stay coarse |

The whole block is one unit. Unknown CSQ, a missing check-in, and an invalid fix are left out first; if what remains does not fit, none of the LTE channels are added.

The CayenneLPP object is `MAX_PACKET_PAYLOAD - 4` bytes (180). The reply is a 4-byte tag plus that buffer. A direct `createDatagram` accepts at most 167 bytes of plaintext (2-byte MAC plus up to 15 bytes of block padding). A zero-hop `createPathReturn` accepts at most 161 bytes (`path + extra + 5` against `MAX_PACKET_PAYLOAD - 2 - 16`). The LTE block is appended only when it fits in the tighter of those caps and in the free LPP bytes: 157 LPP bytes when the buffer is empty, less whatever voltage and sensors already used. A full block is 30 bytes (RSSI 4, modem 3, age 6, failures 3, battery 3, GPS 11). A longer flood path can still make `createPathReturn` drop the whole reply; that limit already applied to sensor telemetry.

### Auto-location

Default **on**, independent of `lte.mode` (Off / unconfigured still take GPS fixes). First run is after the boot check-in, or `kBootDelayMs+30s` (90 s) if check-ins are off or unconfigured. Kind **BOOT** always accepts a valid exact fix. Later runs are **PERIODIC** (120 s timeout): accept only if there is no stored exact fix or the exact fix moved more than `lte.gps.move` metres (haversine, R=6371000). Interval `0` means boot fix only. Battery below `lte.minv` skips the run (`skipped low battery`, retry in 1 h). Failures (no fix, poor fix, QGPS/modem fail, abort) retry in 1 h, at most 3 consecutive retries, then the normal interval.

Auto-location accepts a fix only with HDOP ≤ 5.0 and sats ≥ 4 (and all 11 `+QGPSLOC` fields). Bench `lte gps` still accepts any parseable fix and stores it as the exact fix, but it does not move the mesh. `lte gps auto` and a server/SMS locate use a 300 s timeout and the same accept rules. When `lte.gps` is off, explicit locate still runs and can refresh the exact store, but does **not** write node lat/lon.

`lte abort` cancels an auto run (`aborted` in `get lte.gps.last`), powers the modem down, and schedules a retry.

### Check-in JSON

`buildStatusJson` adds self-describing keys when they mean something:

| Key | Type | When |
| --- | --- | --- |
| `loc_src` | string | always: `gps` (exact fix in the LTE store, including one reloaded from `/lte.cfg`), `manual` (prefs node lat/lon, not 0/0; coarse cell or typed), or `none` |
| `lat`, `lon` | number | WGS84, 6 decimal places. Exact when `loc_src` is `gps`. Omitted when `loc_src` is `none` |
| `loc_hdop` | number | 1 decimal. Only after a fix taken this boot |
| `loc_sats` | number | only after a fix taken this boot |
| `loc_age_s` | number | seconds since that fix. Omitted after reboot until a new fix |
| `loc_mesh` | string | always: `coarse` or `off` |
| `loc_res` | string | last auto-location: `ok` `moved` `unchanged` `nofix` `poor` `lowbatt` `modem` `off` `aborted` (omit if no run yet) |
| `loc_req` | string | `server` or `sms` on the follow-up check-in that answers a locate request |

`loc_res` `ok` / `moved` means the exact fix was accepted (boot, or it moved by more than `lte.gps.move`). When `lte.gps.mesh` is `coarse`, that is also when the cell was published. When mesh is `off`, `ok` / `moved` means only the exact store was updated. `unchanged` means the fix was not accepted, or the coarse cell did not change. `off` means `lte.gps` is off: a locate can still refresh the exact store and does not write node lat/lon. After a reboot the persisted exact fix is `loc_src` `gps` without `loc_hdop`, `loc_sats`, or `loc_age_s` until the next fix.

Wake codes: `0` timer, `1` boot, `2` sms, `3` locate follow-up.

### Server locate

Worker command `locate` (aliases `gps`, `loc`) in the check-in response. Ack `locate queued`, or error `rate limit` / `low battery`. After the modem is down, Idle starts a 300 s LOCATE run. Success or failure arms a follow-up check-in (`gForceCheckin`, wake `3`, `loc_req`) unless the battery is low. A locate request less than 300 s after the previous locate run ended is `rate limit`. Not accepted as `cli lte gps auto`.

### SMS locate (Hologram C2D, no reply)

Command body: `<lte.sms.pass> loc` (aliases `gps`, `locate`; verb case-insensitive; passphrase exact and non-empty). No sender allowlist (`lte.sms.allow` is not used). Never sends an SMS; the result goes out in the next check-in JSON. Logs only `lte sms: loc`, never the passphrase or raw body.

Release image (`LTE_SMS_ENABLE` off): after a successful check-in, if `lte.sms.pass` is set, the firmware polls `AT+CMGL="REC UNREAD"`, matches `loc`, deletes inspected messages, then shuts the modem down. A poll failure does not fail the check-in. An SMS sent while the modem is off waits at the carrier until the next check-in attach, so latency is up to `lte.interval`. Real-time SMS needs the `LTE_SMS_ENABLE` listen build, which also handles `<pass> loc` in `prepareSms` before the allowlist (no reply).

---

## Pin map

Arduino pin = nRF port via `mc/variants/rak4631/variant.cpp` `g_ADigitalPinMap` (0–31 = P0.00–P0.31, 32–47 = P1.00–P1.15).

| Signal | nRF / Arduino | Source | Status |
| --- | --- | --- | --- |
| WIS_PWRKEY | P0.17 / `WB_IO1` (17) | [RAK5860 DS](https://docs.rakwireless.com/product-categories/wisblock/rak5860/datasheet/) pin 29 WIS_PWRKEY, Active High, on 500–1000 ms, off 650–1500 ms. [RAK4631 Zephyr pinout](https://docs.zephyrproject.org/latest/boards/rakwireless/rak4631/doc/index.html) IO connector pin 29 = IO1 = P0.17. `variant.h:44`. Code pulse 800 ms on / 1000 ms off. | **VERIFIED** (doc + code) |
| nRF TX → BG77 RX | P0.16 / `PIN_SERIAL1_TX` (16) | Zephyr: IO pin 33 TXD1 = P0.16 UART1_TX. RAK5860 pin 33 WIS_TX = BG77 MAIN_RX. `variant.h:127`. 115200. | **VERIFIED** (doc + code). Baud is Quectel/RAK example default, not a number in the RAK5860 DS table. |
| nRF RX ← BG77 TX | P0.15 / `PIN_SERIAL1_RX` (15) | Zephyr: IO pin 34 RXD1 = P0.15. RAK5860 pin 34 WIS_RX = BG77 MAIN_TX. `variant.h:126`. | **VERIFIED** (doc + code) |
| 3V3_S / GNSS bias | P1.02 / `WB_IO2` (34) | RAK5860 DS: “3V3_S is controlled by IO2 of WisBlock (P1.02 of NRF52840)” and must be HIGH for the active GNSS antenna. [RAK19007 DS](https://docs.rakwireless.com/product-categories/wisblock/rak19007/datasheet/): IO2=1 turns 3V3_S on. `variant.h:45`. Held LOW except during `lte gps`. | **VERIFIED** (doc + code) |
| WIS_DISABLE | P0.21 / `WB_IO3` (21) | RAK5860 pin 31 WIS_DISABLE. Zephyr IO pin 31 = IO3 = P0.21. `variant.h:46`. Not driven (Hi-Z). Function (RF mute vs something else) is not described in the DS comment table. | Pin **VERIFIED**. Function **UNVERIFIED** |
| WIS_RI | P0.24 / `WB_I2C2_SDA` (24) | RAK5860 pin 35 WIS_RI. Zephyr IO pin 35 = I2C2_SDA = P0.24. `variant.h:55`. Used only if SMS is compiled in. Polarity (active-low) is a guess. | Pin **VERIFIED** (connector numbers). Polarity **UNVERIFIED** |
| Battery ADC | P0.05 / `PIN_VBAT_READ` | `variant.h` PIN_A0=5, `RAK4631Board::getBattMilliVolts()`. | **VERIFIED** (code) |

SX1262 uses Arduino 37–47 (`SX126X_POWER_EN`, NSS, DIO1, BUSY, SPI). No overlap with IO1/IO2/UART1. LEDs are P1.03/P1.04. `initVariant()` only touches LEDs. `RAK4631Board::begin()` does not drive IO1/IO2 (the IO2-high constructor is `#ifdef ETHERNET_ENABLED` only). `PIN_GPS_1PPS` is 17 (same as IO1); GPS is compiled out (`-UENV_INCLUDE_GPS`).

---

## AT commands used

| Command | Where | Status |
| --- | --- | --- |
| `AT`, `ATE0`, `AT+CFUN=1`, `AT+CPIN?` | bring-up / `lte test` | Quectel / RAK. No-SIM: `+CME ERROR: 10` / NOT INSERTED → abort check-in immediately (no 180 s registration hunt). |
| `ATI`, `AT+QGMR`, `AT+GSN` | `lte test` | Quectel identification / IMEI. |
| `AT+QCFG="iotopmode"`, `"band"`, `"nwscanseq"` | `lte test` (query) | Quectel. Check-in still *sets* Cat-M1 scan as before. |
| `AT+CFUN?`, `AT+CSQ`, `AT+QCSQ` | test / check-in | Quectel. |
| `AT+COPS=?` | `lte test scan` only, ~180 s | Needs RF. No-SIM may error. |
| `AT+CMEE=2`, `AT+QGPSCFG="outport","none"`, `"priority",0`; `AT+QGPS=1` (up to 5 tries); `AT+QGPSLOC=2` for 5 min; `AT+QGPSEND` | `lte gps` | Quectel GNSS. CME 504 / session ongoing = already on. CME 516 = not fixed yet. CME 505 restarts QGPS. |
| `AT+QPOWD=1` then `POWERED DOWN` | every session end | RAK DS / Quectel. Fallback PWRKEY off pulse. |
| HTTPS / SSL set | check-in | **`seclevel` 0** — TLS cert check OFF (bench). `QHTTPGET` argument order still a guess. |

---

## Firmware OTA (no extra flash)

The LTE image compiles this path (`-D LTE_OTA=1`, board name `RAK_4631_repeater_lte`). RAM is 256 KB and the app is about 487 KB, so the image is not staged in RAM. The BG77 keeps it in `UFS:ota.bin`. The nRF verifies it, then a RAM-resident flasher streams it page by page into internal flash.

Placeholder (nothing is fetched until you set a real host):

```
set lte.ota.url https://<your-host>/rak-lte/manifest.txt
```

### Manifest

Key=value lines, `#` comments, LF or CRLF. Unknown keys are ignored. Required:

```
board=RAK_4631_repeater_lte
version=<string, 1..31 chars>
build=<git short sha>
size=<decimal bytes>
sha256=<64 lowercase hex>
url=<https url of the raw app .bin>
sig=<128 lowercase hex>
```

`sig` is optional in the file format and required by `lte update check` and `lte update start`. `board` must match the compiled env. `4096 < size <= 0xC7000`. The signature is not over the raw file bytes. Firmware and `make-ota-manifest.py` both sign this canonical message, built from the parsed fields (order, comments, whitespace, and CRLF do not matter):

```
rak-lte-ota-v1
board=<board>
version=<version>
build=<build>
size=<decimal>
sha256=<64 lowercase hex>
url=<url>
```

Each line ends with `\n`. The `sig=` line is not part of the message. Any change to a signed field changes the message.

Generate a key once, sign each image, publish the public key to the repeater:

```sh
python3 tools/rak-lte/ota-keygen.py --out ota-key
# prints the public key and the two paths. The seed stays in ota-key.key (mode 0600).

python3 tools/rak-lte/make-ota-manifest.py firmware.bin \
  --version 0.2.0 --build abcdef1 \
  --url https://<your-host>/rak-lte/firmware.bin \
  --key ota-key.key \
  -o manifest.txt

python3 tools/rak-lte/make-ota-manifest.py manifest.txt --verify ota-key.pub
```

`firmware.bin` is the PlatformIO app image (vector table at byte 0, not a full-chip dump). The script checks the stack pointer, the reset vector, and the size, and prints the lowercase SHA-256. It never prints the seed. Without `--key` the manifest is unsigned, which the device will reject once a pubkey is required.

On the repeater (admin, USB or remote): `set lte.ota.pubkey <64 hex>`. `get lte.ota.pubkey` shows only the first 8 hex digits. `set lte.ota.pubkey -` clears it. Old `/lte.cfg` files with no `ota_pub` line still load; the key stays unset.

### Flow

1. `lte update check` and `lte update start` refuse immediately with `Err - set lte.ota.pubkey` when no key is stored, before they look at the URL. With a key, check powers the modem the same way a check-in does and HTTPS GETs the manifest (at most 1 KB) into RAM. The signature over the stored manifest is checked before anything else: a missing or bad signature is `update: err sig` (status and `lte last`). The immediate command reply stays `OK checking - read: lte update status`. Only after the signature verifies does it hash the running app from `0x26000` for `size` bytes. Result, also in `lte last`: `update: current <ver> (<build>)`, `update: available <ver> <build> <size>`, or `update: err <reason>`. Whether the image is current is the SHA-256 of those flash bytes compared to the manifest `sha256`. The manifest `build` is only a label: a firmware built from the commit before it is committed embeds the parent sha, so the ids can match while the bytes differ.
2. `lte update start` runs that check again, then refuses unless the battery is at least `lte.ota.minv`, an update is available, and preflight passes. It deletes any old `UFS:ota.bin`, downloads the bin, checks `AT+QFLST` size, and verifies the file SHA-256. Immediately before the flasher it checks the signature again, over the stored manifest, with the public key currently in RAM, and requires that manifest hash to equal the file hash. A cleared key or a bad signature aborts with `update: err sig` and deletes the file. A SHA mismatch deletes the file and reports `update: err sha mismatch`.
3. `lte update status` is one line: phase (`idle`, `checking`, `downloading`, `verifying N%`, `ready`, `flashing`, `done`, `err`), the last result, manifest version and size when known, the previous reboot's flasher record (`last flash: ok 487116B`, `last flash: dryrun fail p37 -> old app kept`, or `last flash: none`), and `pub=set` or `pub=none`.
4. `lte update abort` works until the CPU enters the flasher. `lte abort` and `lte off` do the same. After the jump the CLI is not running.
5. `lte update clear` deletes `UFS:ota.bin` and `UFS:ota.sha`.

A successful flash does not power the modem on the next boot (that would race the 60 s check-in and cost battery). `UFS:ota.bin` is deleted at the start of the next `lte update check` or `lte update start` only. `lte update local` does not delete it, so a bench file can be flashed again. `lte update clear` always deletes both names.

### Preflight

Refused before the download and again before the flash:

- `NRF_UICR->NRFFW[0]` must be `0xF4000` (`Err - uicr bootloader`).
- Image size in range. First word (SP) inside RAM and 4-aligned. Second word (reset) odd and inside the image.
- Bootloader settings at `0xFF000`, plus the ACL write-disable bit:
  - `bank_0 == 0x0001` and `bank_0_crc == 0` (UF2): leave the settings page alone.
  - Settings page not ACL-protected: the flasher rewrites `bank_0=0x0001`, `bank_0_crc` = Nordic CRC-16 of the new image, `bank_0_size` = new size. The rest of the 4 KB page is copied unchanged. A computed CRC of 0 is refused (`update: err crc16 is 0`) because the bootloader treats 0 as "do not check".
  - ACL-protected and `bank_0 == 0xFFFF`: allowed. Only bootloader 0.11.0+ (Feb 2026) write-protects this page, and that bootloader also accepts a plausible vector table when `bank_0` is `0xFFFF`. The page is left alone.
  - ACL-protected and (`bank_0_crc != 0` or `bank_0` is neither `0x0001` nor `0xFFFF`): `Err - bootloader locks settings; flash once by UF2 to enable OTA`. ACL cannot be undone until reset, so one UF2 drag-drop (which stores CRC 0) is the remedy.
- Any ACL region with write-disable overlapping the app (`0x26000..0xED000`) is `Err - acl locks app flash`.

### Verify, then the flasher

Verify runs in the normal app. It opens the UFS file read-only and reads 4096-byte `AT+QFREAD` chunks. The UART ring is 64 bytes, so each chunk is spun to completion (LoRa stalls for that chunk, not for the whole download). One pass computes SHA-256, the Nordic CRC-16, and a CRC-32 (IEEE, poly `0xEDB88320`) of each 4096-byte page. The table is at most 199 entries. A framing error retries up to 3 times.

The flasher (`OtaFlasher.cpp`) then:

1. Sleeps the LoRa radio, unmounts LittleFS, drains the modem UART, stops USB, disables the SoftDevice if it is on, masks every IRQ, stops UARTE0, starts the crystal, and copies every constant into a RAM struct.
2. Jumps to code in `.data.ota_ram` (startup copies `.data*` into RAM). That code calls nothing in the app flash: no libc, no jump tables, no string literals. `tools/rak-lte/check-ota-ram.py` fails the build image if a branch or a literal pool word points at `0x26000..0xED000`, or if `g_ota_persist` is outside `0x20006000..0x20006020`.
3. Dry-run: read and CRC-check every page, no flash writes. A failure records `dryrun fail pN` and resets. The old app is untouched.
4. Point of no return, in order: erase app page 0 (vectors become `0xFFFFFFFF`, so the bootloader treats the app as absent); rewrite the settings page only when preflight said so; write pages 1..N-1 with a read-back and up to 3 erase/rewrite tries; erase leftover pages of a longer old image, never at or past `0xED000`; read page 0 again and write it last, highest word first, so the stack pointer at `0x26000` is the last word stored; record `ok <size>`; reset.
5. Erase and program only touch page-aligned addresses in `0x26000..0xED000`, or exactly `0xFF000` when a settings rewrite was requested. Anything else records a guard error and resets.
6. If a page read keeps failing after page 0 is erased, the flasher retries for a bounded stretch (40 rounds of 8 tries, on the order of several minutes; there is no SysTick) and then resets. The app is absent, so the bootloader stays in DFU. Recover with a double-tap reset and a UF2, or a `.zip` over USB. A half-written app cannot run: the vector table is written last, and when the settings page is writable the CRC-16 also has to match.
7. Before every reset the RAM code sends `AT+QPOWD=1`. A system reset does not power the BG77 off, and the next boot's PWRKEY pulse would toggle it off.

### Bench test without a SIM

`lte update local` and `lte ufs` talk AT only. They do not register or open a socket.

```sh
python3 tools/rak-lte/ota-local-test.py --port /dev/ttyACM0 \
  --bin mc/.pio/build/RAK_4631_repeater_lte/firmware.bin
```

`--no-flash` stops after the upload. The script removes `ota.bin`, uploads it with `lte ufs put` (1024-byte blocks waiting for `A`, or 256-byte writes if the modem rejects ack mode), checks the size, and warns if the Quectel XOR-16 does not match the local guess. Commands are CR only. A stray `Unknown command` from an empty line is ignored. It then sends `lte update local <sha256>`. `Err - lte busy` is retried every 2 s for about 30 s, which covers the modem hold or an AT session that is still releasing. The script follows `lte update status` until `done`, an error, or the flasher drops the USB port. After the port vanishes it polls any `/dev/ttyACM*` for up to 10 minutes (the number often changes, `ttyACM0` to `ttyACM1`), sends `lte update status` again, prints that line, and stops. `lte update local` is serial only and does not check a signature: there is no manifest on this path.

`lte ufs put` is blocking and serial-only. After `ufs: CONNECT` do not type on that port until `ufs: done <size> <xor16hex>`. The checksum is hex with no `0x` prefix (`+QFUPL: 487780,ea26`). A good upload leaves the modem on for 180 s (`lte status` shows `run=hold`) so the next command does not pulse PWRKEY. An idle `lte at` session is released the same way, modem left on, when the next `lte update` or `lte ufs` command needs it. A test, a GPS poll, an AT command still in flight, or a running OTA job still returns `Err - lte busy`.

### Ranked risks

1. Power loss after page 0 is erased and before the new vectors are written leaves no bootable app. USB DFU (double-tap + UF2, or a `.zip`) is the recovery. This is the design, and it is still the highest operational risk.
2. A UF2-flashed unit keeps `bank_0_crc == 0`, so the bootloader does not CRC the new image. A torn write that still has a plausible vector table could boot. Images flashed by a `.zip` DFU get a real CRC when the settings page is writable.
3. Bootloader 0.11+ ACL-locks the settings page. If `bank_0_crc` is already non-zero, OTA refuses until one UF2 flash. ACL cannot be cleared without a reset.
4. `AT+QHTTPGET=300` / `AT+QHTTPREADFILE` timeout 300 is a guess (80 s is tight for ~500 KB on LTE-M). An immediate `ERROR` retries with 80. A timeout still fails the update; the old app is unchanged until the flasher erases page 0.
5. The QFUPL XOR-16 used by `ota-local-test.py` is a guess. The script warns and still trusts the size and the later SHA-256.
6. Ack mode (`A` every 1024 bytes) is what the BG77 documents for `AT+QFUPL` with the fourth argument 1. If that form returns `ERROR`, the firmware retries the 3-argument form and prints `ufs: CONNECT noack`. A short final block is not acked.
7. If `AT+QPOWD` fails, the reset still happens. The next boot's power-on pulse can toggle the modem off; `lte test` or another command turns it back on.
8. Each verify chunk spins the CPU, so LoRa is late for a few hundred milliseconds per page. The multi-minute HTTPS download does not spin; the modem writes UFS itself.
9. The 180 s modem hold after `lte ufs put` draws BG77 current until `lte update local`, `lte off`, or the hold expires.
10. TLS certificate check stays off (`seclevel` 0), same as check-in. The modem will complete TLS with any peer. The manifest and the image are authenticated by the ed25519 signature (`sig=`) over the canonical fields, checked before the download and again immediately before the flasher. SHA-256 still decides whether the running image is already that build.

### What the signature does

Signing stops a forged or edited manifest, and a swapped image, on a link whose TLS certificate is not checked. The device will not report an update or enter the flasher for a download unless `sig` verifies with `lte.ota.pubkey` and the file hash matches the signed `sha256`.

It does not add rollback protection. `lte update` offers an update when the running image hash differs from the signed hash, so an older signed build can be installed on purpose, and a replayed older signed manifest is accepted if the device is told to fetch it. There is no minimum version. A compromised seed is rotated with `set lte.ota.pubkey` (and by publishing only manifests signed by the new key). The bench path `lte update local` skips the signature; it is refused over the mesh (`Err - serial only`).

### Bench fixes (v1.19 LTE)

1. `lte ufs put` parsed `+QFUPL: 487780,ea26` as a decimal checksum, so `ea26` became `ufs: err parse`. The XOR-16 field is hex.
2. `lte ufs ls` stored the head `ufs: listed` and an empty body, because the `+QFLST` lines were copied and then cleared when the job finished. The listing is copied after that. `lte at AT+QFLST="UFS:*"` was already fine.
3. `lte update local` returned `Err - lte busy` right after `lte at` while `lte status` showed `run=-`. Status and the busy check now share one word. `run=hold` while the modem is held on. An idle AT session, or a hold that is no longer needed, is released without powering the modem off so the next OTA command can use it.

## Build id

`variants/rak4631/build_id.py` runs only for `RAK_4631_repeater_lte`. It passes `-D FORK_BUILD_ID=\"<id>\"`, where `<id>` is `git rev-parse --short=8 HEAD`, with `-dirty` when tracked files are dirty, or `unknown` when git does not answer. `lte ver` prints that id. The plain `ver` command appends ` build <id>` on this env when the reply still fits in 159 characters. Upstream `FIRMWARE_VERSION` stays `v1.19.0`.

## Build

From the repo root:

```sh
/workspace/piovenv/bin/pio run -e RAK_4631_repeater
/workspace/piovenv/bin/pio run -e RAK_4631_repeater_lte
# SMS/eDRX proof only (do not ship):
PLATFORMIO_BUILD_FLAGS='-DLTE_SMS_ENABLE=1' /workspace/piovenv/bin/pio run -e RAK_4631_repeater_lte
```

nRF52 UF2 (same as `build.sh`):

```sh
python3 bin/uf2conv/uf2conv.py .pio/build/RAK_4631_repeater_lte/firmware.hex -c -o <out>.uf2 -f 0xADA52840
```

Linker: the LTE env uses `boards/nrf52840_s140_v6_ota.ld`. Flash origin stays `0x26000` (this board JSON still names SoftDevice S140 6.1.1, which is the address the RAK4631 Adafruit bootloader expects). RAM origin is `0x20006020` so a 32-byte NOLOAD `PERSISTENT_RAM` at `0x20006000` can hold the OTA result across `NVIC_SystemReset`. Other RAK envs keep the stock linker script. The bootloader's RAM starts at `0x20008000`.

OTA (no extra flash, in this firmware): the section above. The RAK15001 plan is still only a proposal: [OTA-OPTIONS.md](OTA-OPTIONS.md).
