# RAK4631 + RAK5860 LTE repeater

MeshCore repeater with a Quectel BG77 (RAK5860) check-in path, based on upstream MeshCore **v1.19.0**. This is a bench-stage project. Parts of it are only compiled and checked on the host or on a bench unit, not field tested.

`ver` reports `MeshCore RAK LTE Repeater 1.0.0-beta.1 build <sha8> (<YYYY-MM-DD>) based on MeshCore v1.19.0`. `lte ver` reports `MeshCore RAK LTE Repeater 1.0.0-beta.1 seq <n> build <sha8> board RAK_4631_repeater_lte ota=1`. The sha is `git rev-parse --short=8 HEAD`, plus `-dirty` when tracked files are modified. `seq` is `git rev-list --count HEAD`. The date is UTC `YYYY-MM-DD` from the build. Protocol field `FIRMWARE_VER_LEVEL` stays 2.

**TLS certificate check is on by default** (`lte.tls verify`). The modem verifies every HTTPS peer (check-in, manifest, and the redirect target) against a CA bundle in flash. `set lte.tls off` is USB serial only and is the bench escape hatch.

Hardware: RAK4631 (nRF52840 + SX1262) on RAK19007, RAK5860 in the IO slot, 1S Li-ion. Hologram APN default is `hologram`. SIM is not required for `lte test`.

UF2: build env `RAK_4631_repeater_lte` and convert `firmware.hex` (see the root README). Stock `RAK_4631_repeater` is unchanged.

## Manual setup (no web flasher)

Use this on a phone, in Firefox or Safari, or on any computer where the [web flasher](https://flasher.mesh-utility.org) cannot open the USB port.

1. **Put the firmware on the board.** Plug the repeater into a computer by USB and press its reset button twice quickly. A USB drive named `RAK4631` appears. Download the [`.uf2` file](https://flasher.mesh-utility.org/firmware/rak4631-rak5860-lte/v1.0.0-beta.1-89ebde36/MeshCore-RAK-LTE-Repeater-RAK4631-v1.0.0-beta.1-89ebde36.uf2) and drag it onto that drive (or the latest from the [releases page](https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases) once published). The board restarts by itself when the copy finishes.
2. **Get an enrollment key.** Sign up or sign in at the [LTE Portal](https://lte-portal.mesh-utility.org), click **Add a repeater**, then **Create key**, and copy the key. Treat it like a password.
3. **Type the setup commands.** Use any serial terminal at 115200 baud, the MeshCore web console, or the MeshCore app's remote admin (log in as admin). Send these one line at a time, using your own key and password:

   ```
   password <new admin password>
   set lte.enroll <your key>
   set lte.apn hologram
   set lte.mode periodic
   set lte.interval 86400
   set lte.loc hidden
   reboot
   ```

   - `lte.interval` is the heartbeat, in seconds (60 to 604800, default 86400 = 24 h). The modem stays on. With `lte.push` on, a portal update or check reaches the repeater right away through the SIM.
   - `lte.loc` is optional: `hidden` (the default, keeps the location off the portal), `coarse` or `precise`.
   - The key is write-only. `get lte.enroll` only prints `set` or `(none)`.
   - `lte.url` is the built-in portal and is read-only (`get lte.url`). `lte.tls` can only be changed over USB serial. You do not need either of them for this.
4. **Check the portal.** After the reboot the repeater checks in, uses the key once to sign itself up, and then appears under **Repeaters** in the portal.

## Power

The LTE env adds `-D NRF52_POWER_MANAGEMENT` (RAK4631 already has `PWRMGT_*`, the 3300 mV boot lock, LPCOMP wake, and `RAK4631Board::initiateShutdown`), `-D FORK_POWER_SAVING=0`, and `-D FORK_MODEM_LIGHT_SLEEP=0`.

Beta.1 runs with stock MeshCore power behaviour. The BG77 stays powered, at `AT+CFUN=1`, awake, and registered between check-ins (about 20 mA idle). There is no `AT+QPOWD`, no PWRKEY stay-off, no `AT+QSCLK`, no PSM (`AT+CPSMS=0`), no eDRX (`AT+CEDRXS=0`), and no `AT+CFUN=0` or `AT+CFUN=4`. `lte.minv` and `lte.ota.minv` are still stored for old configs and do not gate check-ins, GPS, or OTA. PSM, eDRX, and sleep come in a later release.

`FORK_POWER_SAVING=1` compiles the old fork default that turns the stock `powersaving` preference on before prefs load. It does not power the modem off. `FORK_MODEM_LIGHT_SLEEP=1` may send `AT+QSCLK=1` after `CEREG` 1 or 5 (RI on P0.24, DTR high on P0.25). Beta.1 leaves that flag at 0 and does not send `AT+QSCLK` at all. `lte off` is refused (`Err - LTE stays on (lte off removed)`). `lte abort` cancels the session only. `lte.mode off` stops the check-in timer and leaves the modem up.

| Command | Reply |
| --- | --- |
| `get pwrmgt.support` | `> supported` |
| `get pwrmgt.source` | `> external` when VBUS is present, otherwise `> battery` |
| `get pwrmgt.bootmv` | `> <n> mV` (the boot ADC sample; boot lock is 3300 mV) |

The stock `powersaving` preference defaults off, matching MeshCore v1.19. A saved `pwr_sav_en` still wins. With the preference on, `board.sleep()` runs only when the mesh has nothing outbound and `lteCheckinActive()` is false. That is false during a check-in's AT and HTTP, and during an OTA job or the modem-on hold after `lte ufs put`. It is true in periodic idle. Idle no longer means the modem is off: the BG77 stays registered. LTE itself never sleeps the MCU. The radio stays on stock RX (this tree has no RX duty-cycle).

Commands are fetched only at check-in. Nothing polls the server. The BG77 ring pin (RI) helpers stay compiled for a later push wake. With `FORK_MODEM_LIGHT_SLEEP=0` they are not armed on a schedule and `AT+QSCLK` is not sent.

`initiateShutdown` (boot lock, low battery, or user power-off of the board) calls `lteCheckinShutdownModem()` before the existing LoRa power-off and `SYSTEMOFF`. That hook drives WB_IO2 / P1.02 (3V3_S) low and does not send `AT+QPOWD` or pulse PWRKEY. The next boot probes `AT` before any on-pulse, so a module that is still powered is not toggled off. GNSS bias is high only during an `lte gps` run.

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

### 3. LTE with no SIM

Boot (USB serial) includes:

```
lte: check-in armed
lte: TLS verify
lte: not configured (set lte.enroll, or lte.id and lte.token); modem stays on
```

The periodic check-in **does not power the modem** until the node is enrolled or `lte.id` and `lte.token` are both real (not `device-id` / `REPLACE_WITH_DEVICE_KEY`). The check-in origin is always the built-in `https://lte-portal.mesh-utility.org` (`LTE_DEFAULT_URL`; a compile-time override is for dev builds only). A stored `url=` line is parsed and discarded. The next save omits `url=`. `get lte.url` returns that built-in origin. `set lte.url` replies `Err - lte.url is fixed in firmware`.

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

`get lte.token` prints `(none)` if empty or still the `REPLACE` placeholder, otherwise `set`, plus ` ...` and the last 4 characters when the token is at least 12 characters. Never the token.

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
> AT+CFUN=1
OK
> AT+QSIMDET?
+QSIMDET: 1,0
> AT+QSIMSTAT?
+QSIMSTAT: 0,0
> AT+CPIN?
+CME ERROR: 10
SIM not detected (CPIN not inserted, CME 10): reseat the SIM and check it is a nano-SIM seated the right way up (check the RAK5860 SIM slot)
> AT+QINISTAT
…
> AT+QCCID
…
> AT+CEREG?
…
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
lte: modem stays on
lte test: PASS AT=yes IMEI=<imei> FW=<rev>
```

If there is no `RDY` within ~25 s the firmware still tries `AT` (`lte: no RDY (trying AT)`). If the modem never answers: `lte test: FAIL AT=no …` and `lte last` shows `test: FAIL AT=no`. The modem is not left off: one PWRKEY recover cycle runs, then a power-on retry every 60 s, and `modem` reads `Error` until that succeeds. On success, `lte last` is `test: PASS IMEI=<imei> FW=<rev>` plus one entry per step, and the serial log says `lte: modem stays on`.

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

Raw AT. The idle timer (default 600 s) ends the bench and leaves the modem on. `lte off` is refused (`Err - LTE stays on (lte off removed)`). `lte at` and `lte at!` send the typed AT string as-is, including commas and quotes. After each power-up the firmware polls `AT+CPIN?` (and `AT+QINISTAT`) before the first SIM command, unless the command is `AT`, `ATI`, `AT+CGMR`, or `AT+GSN` / `AT+CGSN`. A hot check-in also starts at that SIM probe, then `CEREG`, then PDP, before TLS. `lte last` reports `SIM ready after N.N s` or the SIM state if that wait ends. `lte modem reset` sends `AT+CFUN=1,1` and falls back to a PWRKEY cycle that ends with the modem on. It is USB serial or mesh admin only.

```
lte at AT
lte at ATI
lte at! 30 AT+CFUN=1,1
lte timeout 10
lte idle 600
lte modem reset
```

When you have a Hologram SIM, enroll is the usual path. The key is write-only (USB serial or an authenticated mesh admin). `get lte.enroll` prints `set` or `(none)` and never the key.

```
set lte.enroll <portal-enroll-key>
set lte.apn hologram
set lte.interval 86400
lte checkin
```

The next check-in reads `AT+QCCID` as soon as the SIM is READY (and again before the HTTPS body), then `POST /enroll` with `X-Enroll-Key`. On HTTP 200 with a valid `id` and 43-character token, those are written to `/lte.cfg`, read back, and only then is the enroll key cleared. The same session continues with a normal status check-in. A 404 backs off for at least one hour. The key and the token are not logged (the success line shows the id and the last 4 characters of the token).

Hand-set credentials still work. The check-in server is built in (`get lte.url`):

```
set lte.id <device-id>
set lte.token <ingest-key>
```

`set lte.mode` accepts `off` or `periodic` (`Err - off|periodic` otherwise). Periodic is the default. An old `/lte.cfg` line `mode=sms` loads as periodic and is saved back as `periodic`. Mode `off` does not enroll and does not check in.

### 4. How to tell the repeater works

- `advert` succeeds and a phone/companion on 910.525 / 62.5 / SF7 / CR5 hears it.
- `neighbors` lists nearby nodes after they advert.
- LoRa still repeats while `lte test` / `lte gps` is running.
- With no token configured, `lte status` shows `configured: no`. The modem still powers on and registers. Check-ins wait until an enroll key or id and token are set.

### Remaining risks

- **Clock.** HTTPS fails closed with `tls: no valid time` until the network clock reads a year of 2025 or later. A bench with no SIM never gets that far.
- PWRKEY / UART / IO2 are documented; RI polarity and WIS_DISABLE function are not continuity-checked.
- `RDY` may appear on USB and not UART on some BG77 firmware; the test still tries `AT`.
- No SIM: attach, HTTP, and `lte checkin` cannot succeed. `lte test` should still talk to the modem.
- USB power is not enough for the RAK5860 (datasheet). Use the battery.
- Single-bank app flash. OTA is in this UF2 (no extra flash chip). See [Firmware OTA](#firmware-ota-no-extra-flash) and [OTA-OPTIONS.md](OTA-OPTIONS.md).

---

## Defaults (this UF2)

| Item | Value |
| --- | --- |
| Mode | `periodic` (check-in timer only; modem stays registered). `off` stops check-ins and does not power the modem down |
| Interval | 86400 s, a 24 h heartbeat (CLI `set lte.interval`, 60–604800). The modem stays registered. Portal update and check commands arrive immediately through the SIM when `lte.push` is on |
| APN | `hologram` |
| URL | `https://lte-portal.mesh-utility.org` when none is stored. USB serial may override |
| id / token | placeholders until enroll or a manual set. Not configured → no check-in; modem stays on |
| Enroll key | empty. `set lte.enroll <key>` (20..64 of `A-Za-z0-9_-`). Omitted from the file when empty |
| Location policy | `lte.loc` `hidden` (also `coarse`, `precise`) |
| Low-battery skip | removed. `lte.minv` 3400 mV is stored and ignored |
| GPS auto-location | on, interval 12 h, move 200 m, mesh coarse, grid 1000 m. Boot 300 s, periodic 120 s |
| Failure backoff | 5 min, 10, 20, 40 … cap at min(interval, 1 h); reset on success. A 24 h heartbeat does not stretch this to a day. Enroll 404 / bad body: 1 h. SIM missing / not ready / PIN / PUK / failure: 30 s, 60 s, 2 min, then every 5 min for the first hour after boot or an `lte.*` change, then the normal ladder. The modem stays on between those retries. A SIM failure does not clear the enroll key or the token |
| Per-attempt cap | 180 s check-in, then the modem stays on (Ready, or a power-on retry every 60 s) |
| Commands | full check-in `GET /api/dev/<id>/commands?src=checkin`. Text messaging is not implemented. With `lte.push` on, a Hologram cloud message on UDP 4010 runs that check-in now |
| TLS | `lte.tls verify` (default). `off` is USB serial only |

---

## CLI (LTE)

Works on USB serial and remote admin (`MyMesh::handleCommand`). Every reply is one line, at most 159 characters. USB serial still prints the long `lte status` / `lte help` dumps and the live AT trace. Mesh and dashboard `cli` jobs get only the short reply; read details with `lte last`.

| Command | Effect |
| --- | --- |
| `lte` / `lte help` / `lte help 2` / `lte help 3` | Short command pages (serial also prints the full list). Page 3 is OTA and UFS |
| `lte status` | One line: `mode=… int=… cfg=… modem=… run=… enroll=… last=… fails=… next=… csq=… sim=… cme=… icc=… reg=…`, plus `power: stock (modem always on)` when it fits in 159 characters. `modem` is `Registered`, `Searching`, `No SIM`, or `Error`. `icc` is the last 4 digits of the ICCID. `cfg` is `yes`, `enr`, or `no`. `run` is `-`, `test`, `gps`, `at`, `reset`, `reg`, `checkin`, `push`, `ota`, or `hold`. `push=udp:<port>,up` or `push=off` is added when the line still fits. USB serial also prints the long dump, including the power line (full ICCID, battery, TLS, RSRP/RSRQ, operator, QSIMSTAT/QSIMDET). The line does not send AT |
| `lte test` / `lte test scan` | Non-blocking self-test; scan adds `AT+COPS=?` (~180 s). Reply `OK started - read result: lte last` |
| `lte gps` | GNSS fix up to 5 min; IO2 high then low. Any fix. Reply `OK started (up to 5 min) - read: lte last` |
| `lte gps auto` | One auto-location run now (300 s, HDOP≤5 and sats≥4, same apply rules as periodic). Reply `OK started (up to 5 min) - read: lte last` |
| `lte at <cmd>` | Raw AT; 10 s timeout; idle 600 s then off. The typed bytes, including commas and quotes, are what the modem receives. Reply `OK sent - read: lte last`. Once per power-up, a SIM-touching command waits for CPIN (up to 20 s) first. `AT`, `ATI`, `AT+CGMR`, `AT+GSN`, and `AT+CGSN` skip that wait |
| `lte at! <sec> <cmd>` | Same, timeout 1–180 s. `lte at! 30 AT+CFUN=1,1` sends `AT+CFUN=1,1` |
| `lte modem reset` | `AT+CFUN=1,1`, wait up to 30 s for `RDY` or an AT answer, then one PWRKEY off-then-on cycle that always ends powered on. Reply `OK` immediately. Result is `lte last`. Clears the SIM-probe cache and keeps the last ICCID. Then CEREG is checked again. USB serial or mesh admin. Refused while OTA is busy and refused for a dashboard job |
| `lte timeout <sec>` | Default AT timeout |
| `lte idle <sec>` | Idle AT session 10–600 s (default 600). The session ends. The modem stays on. `lte last` records `modem stays on: idle timeout N s; AT session ended` |
| `lte abort` | Stops the session and leaves the modem on (`gps: aborted` in `lte last`). `lte off` replies `Err - LTE stays on (lte off removed)` |
| `lte checkin` | Queue HTTPS check-in (refused if mode is off, not configured and not waiting to enroll, or busy) |
| `lte last [n]` | Page n of the last test / gps / at / user check-in (RAM only, 2048-byte body) |
| `lte ver` | `MeshCore RAK LTE Repeater 1.0.0-beta.1 seq <n> build <id> board RAK_4631_repeater_lte ota=1` |
| `get lte` / `get lte.*` / `set lte.*` | Prefs in `/lte.cfg`. The token is never echoed |
| `get/set lte.enroll` | Write-only enroll key, 20..64 of `A-Za-z0-9_-`. Empty clears it. `get` is `set` or `(none)`. USB serial or mesh admin. A dashboard job is `Err - not allowed remotely`. The value is never printed |
| `get/set lte.loc` | `hidden` (default), `coarse`, or `precise`. Input aliases `none` = `hidden`, `exact` = `precise`. Stored and printed as the canonical word. USB serial or mesh admin. Not a dashboard job |
| `lte simdet` / `get/set lte.simdet` | `auto` (default), `on`, or `off`. `auto`: if `AT+CPIN?` says not inserted and `AT+QSIMDET?` enable is 1, write `AT+QSIMDET=0,0` once per boot and reboot the modem with `AT+CFUN=1,1`. `off`: clear detection before trusting CPIN. `on`: never write. USB serial or mesh admin. A dashboard job is refused. `Err - auto\|on\|off` |
| `get/set lte.tls` | `verify` (default) or `off`. Setting it is USB serial only (`Err - serial only` from mesh admin and from a dashboard `cli` job). `off` skips the clock check and the CA file and uses `seclevel` 0 |
| `get/set lte.gps` | `on` or `off`, default on. Independent of `lte.mode` |
| `get/set lte.gps.interval` | Hours 0..168, default 12. `0` = boot fix only |
| `get/set lte.gps.move` | Metres 10..20000, default 200. Periodic/locate accept if the exact fix moved farther, or if no exact fix is stored |
| `get/set lte.gps.mesh` | `off` or `coarse`, default `coarse`. `coarse` publishes a grid cell on the mesh. `off` never writes node lat/lon |
| `get/set lte.gps.grid` | Cell size in metres, 100..50000, default 1000. `Err - 100..50000` |
| `get lte.gps.last` / `set lte.gps.last -` | Last auto-location summary (RAM, not in `/lte.cfg`). Exact on USB serial, LTE check-in/dashboard jobs, and an authenticated mesh admin login. `set lte.gps.last -` clears that RAM summary and leaves `fix_lat` / `fix_lon`. Any other set is `Err - read only` |
| `get/set lte.clock.auto` | `on` or `off`, default on. GNSS fix / network time sets the mesh clock (the RAK4631 has no RTC battery). See the prefs table |
| `set lte.ota.url <https>` / `get lte.ota.url` | Manifest URL, max 255 characters. Empty or `-` clears the override and returns to the channel default. `get` prints `(default) <url>` when unset, or the override. An override longer than 159 characters replies `url <n> chars` (USB serial also prints the full URL). `Err - https only` otherwise |
| `set lte.ota.channel beta\|stable` / `get` | Which rolling manifest to use when `lte.ota.url` is empty. Default `beta`. `stable` is the same path with tag `stable`. An explicit URL wins over the channel. `Err - beta\|stable` |
| `set lte.ota.minv <mV>` / `get lte.ota.minv` | Stored, ignored. Default 3900, range 3300..4300 (`Err - 3300..4300`) |
| `set lte.ota.pubkey <64 hex>` / `get lte.ota.pubkey` | Ed25519 key. The built-in release public key is used until an override is stored in `/lte.cfg` as `ota_pub`. `set lte.ota.pubkey -` or `default` clears the override. `set lte.ota.pubkey none` is refused (`Err - key required`) and does not disable verification. `get` prints `default ed25519 2f25da45...` or `override ed25519 <8 hex>...`. Bad length: `Err - 64 hex chars` |
| `set lte.ota.auto on\|off` / `get lte.ota.auto` | Auto-update, default `off`. When on, a due check piggybacks on the next successful check-in. It does not power the modem by itself |
| `set lte.ota.check <1..720>` / `get lte.ota.check` | Hours between auto checks, default 24. `Err - 1..720`. Saved as `ota_check`. An old `/lte.cfg` line `ota_auto_h` still loads into this value (if both lines exist, the later one wins). `get`/`set lte.ota.auto.hours` is the old name for the same value |
| `lte update check` | `OK checking - read: lte update status`, or `Err - lte busy`, `Err - uicr bootloader`, `Err - acl locks app flash`, `Err - bootloader locks settings; flash once by UF2 to enable OTA`. Uses the built-in key and the channel URL when those prefs are unset |
| `lte update start` | `OK started - read: lte update status`. Also `Err - batt 3712mV < 3900` when the last sample is already low |
| `lte update start force` | USB serial, or an authenticated mesh admin. Skips the missing-`seq` and downgrade gates. A dashboard `cli` job and every other remote sender get `Err - serial only`. Still requires a valid signature, matching board, size, and battery. Same `seq` as the running image stays `update: current` |
| `lte update auto` | `auto=off check=24 last=none` (or the last auto-check result, RAM only) |
| `lte update local [sha256] [ufs-name]` | Serial-only bench flash of an existing UFS file. Skips the signature (no manifest). Remote admin gets `Err - serial only`. Same battery and preflight replies. `Err - sha256` if the hex is not 64 digits |
| `lte update status` | One line ending in `pub=default` or `pub=override` and `auto=on` or `auto=off`: `idle \| none \| flash none \| pub=default \| auto=off` |
| `lte update abort` | `OK - aborting` before the flasher. `Err - nothing running` when idle |
| `lte update clear` | Deletes `UFS:ota.bin` and `UFS:ota.sha`. `OK - read: lte update status` |
| `lte ufs put <name> <size>` | Serial only (`Err - serial only` on the mesh). Prints `ufs: CONNECT` or `ufs: CONNECT noack`, then `ufs: done <size> <xor16hex>` |
| `lte ufs ls` / `lte ufs rm <name>` | Serial only. `ls` reply `OK - read: lte last`. `rm` reply `OK - read: lte update status` |

## Remote (mesh) admin CLI

Admin text over the mesh, and a dashboard `cli` job, both get a single-line reply. A non-admin mesh sender gets `Err - admin only` for `lte`, `get lte`, and `set lte.` commands.

| Command | Reply |
| --- | --- |
| `lte` / `lte help` | `lte: status test[ scan] gps[ auto] at <c> at! <s> <c> reset abort checkin unenroll last [n] ver help 2\|3` |
| `lte help 3` | `update check\|start[ force]\|status\|auto\|abort\|clear\|local [sha] [name] \| ufs put\|ls\|rm \| ota.url channel minv pubkey check auto` |
| `lte help 2` | `get lte.url  set/get id token enroll loc apn interval minv mode tls gps* push clock timeout idle simdet` |
| `lte status` | `mode=periodic int=86400 cfg=no modem=Searching run=- enroll=none last=none fails=0 next=-1 csq=99 sim=unk cme=- icc=- reg=-` (`modem` is `Registered`, `Searching`, `No SIM`, or `Error`. `icc` is the last 4; `sim` is `rdy`, `miss`, `pin`, `puk`, `nry`, `err`, or `unk`. When the line still fits in 159 characters it also ends with the power phrase `power: stock (modem always on)`, `push=udp:4010,up` or `push=off`, and with `ago=`, `sf=`, and `flap=` after a flap. USB serial always prints the power line and the push line) |
| `get lte.ota.pubkey` | `default ed25519 2f25da45...` or `override ed25519` plus the first 8 hex digits and `...`. The full key is never in a reply |
| `get lte.ota.url` | `(default) https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/beta/rak-lte.manifest` until an override is set. Channel `stable` swaps `beta` for `stable` in that path |
| `lte test` / `lte test scan` | `OK started - read result: lte last`, or `Err - lte busy` |
| `lte gps` | `OK started (up to 5 min) - read: lte last` |
| `lte gps auto` | `OK started (up to 5 min) - read: lte last`, or `Err - lte busy` |
| `lte at <c>` / `lte at! <s> <c>` | `OK sent - read: lte last` (also when an AT session is already open). The SIM-ready line is in `lte last` |
| `lte modem reset` | Mesh admin: `OK`. Dashboard and any other remote sender: `Err - not allowed remotely`. OTA busy: `Err - ota busy` |
| `lte abort` / `lte checkin` / `lte timeout` / `lte idle` | Short `OK` or the same error as on USB. `lte off` replies `Err - LTE stays on (lte off removed)` |
| unknown `lte …` | `Err - unknown, try: lte help` |
| `lte last` / `lte last <n>` | `[n/m]` plus 140 characters of `head \| body` (reply at most 159). Nothing yet: `(no result yet)`. Bad page: `Err - page 1..m` |
| `lte ver` | `MeshCore RAK LTE Repeater 1.0.0-beta.1 seq <n> build <sha> board RAK_4631_repeater_lte ota=1` (`-dirty` when the tree is dirty). `ota=1` on this image |
| `get lte.token` | `(none)` if empty or the `REPLACE` placeholder; otherwise `set`, and ` ...` plus the last 4 characters when the token is at least 12 characters. The token is never sent. |
| `get lte.tls` | `verify` or `off` |
| `set lte.tls off` | `Err - serial only` (mesh admin and dashboard). USB serial may set `verify` or `off` |
| `lte update auto` | `auto=off check=24 last=none` |
| `lte update start force` | Authenticated mesh admin: same as USB. Dashboard `cli` and any other remote sender: `Err - serial only` |
| `get lte.enroll` | `set` or `(none)`. The key is never in the reply |
| `set lte.url` | `Err - lte.url is fixed in firmware` from USB serial, mesh admin, and a dashboard job. `get lte.url` returns the built-in origin |

### Dashboard command allowlist (portal repeater CLI)

Commands fetched by check-in are matched exactly, before the case-insensitive dispatcher. A mismatch, including a trailing space, a different case, a double space, or a newline inside the command, is acked with an empty output and error `Err - not allowed remotely`.

The portal wakes the repeater on demand through the SIM webhook (a content-free UDP message to `lte.push.port`, 4010). The wake starts a check-in at once; that session fetches `GET /api/dev/<id>/commands` over HTTPS, runs each command and posts its reply on the command ack in the same session. There is no command polling and no SMS.

Top level: `reboot`, `locate` / `gps` / `loc`, `checkin_interval <60..604800>`.

`cli <command>` (the portal repeater CLI), see `remoteCliAllowed`:

| Group | Allowed |
| --- | --- |
| Read-only | `ver`, `board`, `clock`, `neighbors`, `stats-core`, `stats-radio`, `stats-packets`, `sensors`, `sensors read`, `sensor list`, `sensor get <name>`, `i2c scan`, `i2c sensors`, `powersaving`, `lte status`, `lte ver`, `lte last [1..20]`, `lte help [1..3]`, `get lte`, `lte ufs ls` |
| Actions | `advert`, `advert.zerohop`, `discover.neighbors`, `clear stats`, `time <epoch>`, `lte checkin` |
| Updates | `lte update check`, `lte update start` (signed releases only; not `force`, not `local`), `lte update status`, `lte update abort`, `lte update clear` |
| get | mesh and LTE settings without secrets or position (not `prv.key`, `guest.password`, `ro.password`, `bridge.secret`, `lat`, `lon`, `acl`, `lte.url`, `lte.ota.url`, `lte.token`, `lte.enroll`, `lte.gps.last`, `lte.push*`) |
| set | `name`, `owner.info`, `tx`, `af`, `radio`, `freq`, `repeat`, `rxdelay`, `txdelay`, `direct.txdelay`, `advert.interval`, `flood.advert.interval`, `flood.max*`, `extra.sf`, `multi.acks`, `path.hash.mode`, `dutycycle`, `cad`, `int.thresh`, `agc.reset.interval`, `radio.rxgain`, `lte.ota.auto`, `lte.ota.check`, `lte.ota.auto.hours`, `lte.ota.minv`, `lte.gps*` (not `lte.gps.last`), `lte.interval`, `lte.minv`, `lte.clock.auto`, `lte.timeout`, `lte.idle` |
| Modem | `lte at <AT>`, `lte at! <1..60> <AT>`: queries (`?`, `=?`), `AT`, `ATI`, `AT+CSQ`, `AT+QCSQ`, `AT+QNWINFO`, `AT+QSPN`, `AT+CGMR`, `AT+CGSN`, `AT+CIMI`, `AT+CEER`, `AT+QLTS`, `AT+CGPADDR`, `AT+QPING=...`, `AT+QIDNSGIP=...`, `AT+QENG="servingcell"|"neighbourcell"`, `AT+QCFG="<name>"` (read). Up to 2 per wake. They run inside the check-in session after the commands GET, while the TLS socket is closed, and the reply (redacted) goes back on that session's ack. |

`sensors read` is read-only environmental readings (BME280 and other I2C sensors, INA219/INA226/INA260/INA3221 voltage, current and power) and the MCU temperature. It runs the same `sensors.querySensors` call as the mesh telemetry request with the environment permission only, so GPS and position are never included, and it does not touch the modem or start an LTE session. The reply is space-separated `name=value` pairs with lowercase names and numeric values, for example `temperature=21.40 humidity=45.0 pressure=1013.2 altitude=32.0 mcu_temperature=31.25`. When two readings share a measurement name each gets the sensor name as a prefix (`bme280.temperature=21.40 ina219.voltage=13.52`); the same sensor twice adds 2, 3, ... (`ina3221.voltage2`). With INA voltage and current on one channel, power is voltage times current to 3 decimals. No readings: `sensors: none`. Whole readings only: if the 159-character reply does not fit, later readings are dropped. Values keep the LPP resolution (temperature 0.1 C, humidity 0.5 %, pressure 0.1 hPa, altitude 1 m, voltage 0.01 V, current 0.001 A).

Refused: `lte off`, `lte modem reset`, `lte abort`, `lte unenroll`, `lte simdet`, `lte test`, `lte gps`, `erase`, `start ota`, `poweroff`, `shutdown`, `clkreboot`, `password`, `setperm`, `get acl`, `log`, `region`, `gps setloc`, `neighbor.remove`, `tempradio`, `powersaving on/off`, `clock sync`, `lte update local`, `lte update start force`, `lte ufs put/rm`, `cli reboot`, setting `lte.url`, `lte.ota.url`, `lte.ota.pubkey`, `lte.ota.channel`, `lte.tls`, `lte.token`, `lte.enroll`, `lte.id`, `lte.apn`, `lte.mode`, `lte.loc`, `lte.simdet`, `lte.push`, `lte.push.port`, `lat`, `lon`, `advert.loc`, `allow.read.only`, `adc.multiplier`, `bridge.*`, passwords, `prv.key`. Refused AT: `AT+CFUN=` (any set), `AT+QPOWD`, `ATZ`, `AT&F`, `AT&W`, `ATE`/`ATV`/`ATQ`, `AT+IPR`/`IFC`, `AT+QSCLK`, PSM/eDRX writes, `AT+QF*` file commands, `AT+QPRTPARA`, FOTA, `AT+CPIN=`/`CLCK`/`CPWD`, `AT+COPS=`/`CGATT=`/`CGACT=`/`CGDCONT=`/`QICSGP=`/`QIACT=`/`QIDEACT`/`QIOPEN`/`QICLOSE`/`QISEND`, `AT+QSSLCFG=`, `AT+QCFG` writes, `AT+CMEE=`, ICCID reads (`CCID`), GNSS/position, chained commands (`;`).

Replies to the portal pass `remoteRedact`: a decimal with 4 or more fraction digits (coordinates, ddmm.mmmm) becomes `[pos]` and a run of 15 or more digits keeps only its last 4.

The allowlist is `remoteCmdAllowed` in `examples/simple_repeater/lte/RemoteCmd.cpp`. Setters also refuse a dashboard job on their own (`gWorkerCli` or `remote && !adminAuth`), so a command that skipped the allowlist still cannot change the URL, the enroll key, the SIM-detect pref, the location policy, the device id, the mode, or the OTA URL, channel, or public key.

`lte last` is RAM only (lost on reboot). The head is one line; the body is 2048 bytes, entries separated by ` | `. It records `lte test` (one entry per AT step), `lte gps` (searching / fix / no fix / QGPS failure, 5 min), the latest `lte at` reply, and a user `lte checkin` (`checkin: ok` or `checkin: FAIL …`). Periodic check-ins do not overwrite it. `lte abort` sets `<kind>: aborted`. The copy stored for the mesh is coarse: a GPS fix head uses the cell center, and a raw `+QGPSLOC` line is replaced with `+QGPSLOC: (exact position is serial/LTE only)`. USB serial, a dashboard `cli` job, and an authenticated mesh admin read a separate exact copy. Guests and read-only never see it. Adverts stay on the coarse grid (or off).

Long AT replies are stored compactly: the echoed command line and a bare `OK` are dropped, and repeated whitespace is collapsed. A long `AT+QCFG="band"` hex mask is kept whole, then `lte last` pages it at 140 characters per page. Each page is still at most 159 characters (`[16/16] ` plus 140 is 148).

`ver` (serial and remote admin) on this image is `MeshCore RAK LTE Repeater 1.0.0-beta.1 build <id> (<YYYY-MM-DD>) based on MeshCore v1.19.0`. If that line would pass 159 characters the `based on ...` tail is dropped. `lte ver` is `MeshCore RAK LTE Repeater 1.0.0-beta.1 seq <n> build <id> board RAK_4631_repeater_lte ota=1`. Other envs keep `v1.19.0 (Build: <date>)`. The id is `git rev-parse --short=8 HEAD`, plus `-dirty` when `git status --porcelain` reports a tracked change, or `unknown` if git fails. `seq` is `git rev-list --count HEAD`, or 0 if git does not answer. The date is the UTC day of the build.

---

## LTE preferences

Most `lte.*` settings have `get` and `set`. `lte.url` is get-only. A non-admin mesh sender is refused with `Err - admin only` before these run. Dashboard commands arrive only in the check-in reply (`?src=checkin`). There is no `lte` solar preference. Solar state is the stock `batt` line (`solar_chg`).

Who may set: **S** USB serial, **A** authenticated mesh admin, **D** dashboard `cli` job (remote, not admin).

| Name | get / set syntax | Values / range | Default | Persisted | Who may set |
| --- | --- | --- | --- | --- | --- |
| `lte.url` | `get lte.url` | Built-in origin `https://lte-portal.mesh-utility.org`. `set lte.url` replies `Err - lte.url is fixed in firmware` on USB serial, mesh admin, and dashboard. A stored `url=` is discarded on load and is not written back | `https://lte-portal.mesh-utility.org` | n | — |
| `lte.id` | `get lte.id` / `set lte.id <id>` | 1..32. Starts with a lowercase letter or digit, then lowercase, digit, or `-`. `Err - bad id`. A dashboard job is `Err - not allowed remotely` | `device-id` | y (`id`) | S, A |
| `lte.token` | `get lte.token` / `set lte.token <token>` | Serial and mesh admin: 1..80, no space, `"`, or CR. Refused from the portal (dashboard) with `Err - not allowed remotely`; there is no remote token rotation. `get` is `(none)`, `set`, or `set ...` plus the last 4 when the token is at least 12 characters. The placeholder `REPLACE_WITH_DEVICE_KEY` shows as `(none)`. `Err - bad token` | placeholder, shown as `(none)` | y (`token`) | S, A, D |
| `lte.enroll` | `get lte.enroll` / `set lte.enroll [key]` | 20..64 of `[A-Za-z0-9_-]`, or empty to clear. `get` is `set` or `(none)`. The key is never printed. Dashboard: `Err - not allowed remotely` | empty | y (`enroll`, omitted when empty) | S, A |
| `lte.loc` | `get lte.loc` / `set lte.loc <policy>` | `hidden`, `coarse`, `precise`. `none` and `exact` are accepted and stored as `hidden` and `precise`. `Err - hidden\|coarse\|precise`. Dashboard: `Err - not allowed remotely` | `hidden` | y (`loc`) | S, A |
| `lte.simdet` | `lte simdet [auto\|on\|off]` / `get lte.simdet` / `set lte.simdet auto\|on\|off` | `auto` (default) clears hot-plug detect once per boot when CPIN says not inserted and detect is enabled, then `AT+CFUN=1,1`. `off` clears it before the first CPIN. `on` never writes. `Err - auto\|on\|off`. Dashboard: `Err - not allowed remotely` | `auto` | y (`simdet`) | S, A |
| `lte.apn` | `get lte.apn` / `set lte.apn [apn]` | No `"`. Empty is allowed and `get` prints `(empty)`. `Err - bad apn` | `hologram` | y (`apn`) | S, A, D |
| `lte.interval` | `get lte.interval` / `set lte.interval <sec>` | 60..604800 seconds. The heartbeat. `Err - 60..604800` | `86400` (24 h) | y (`interval`) | S, A, D |
| `lte.minv` | `get lte.minv` / `set lte.minv <mV>` | 3000..4300, stored and ignored (no battery gate). `Err - 3000..4300` | `3400` | y (`minv`) | S, A, D |
| `lte.mode` | `get lte.mode` / `set lte.mode <mode>` | `off` or `periodic`. Periodic is the heartbeat. The modem stays on. Other text, including a typed `sms`: `Err - off\|periodic`. An old file with `mode=sms` loads as `periodic`. A dashboard job is `Err - not allowed remotely` | `periodic` | y (`mode`) | S, A |
| `lte.tls` | `get lte.tls` / `set lte.tls verify\|off` | Exactly `verify` or `off`. `Err - verify\|off`. Any remote set, including back to `verify`, is `Err - serial only` | `verify` | y (`tls`) | S |
| `lte.gps` | `get lte.gps` / `set lte.gps on\|off` | `Err - on\|off` | `on` | y (`gps`) | S, A, D |
| `lte.gps.interval` | `get lte.gps.interval` / `set lte.gps.interval <hours>` | 0..168. `0` is a boot fix only. `Err - 0..168` | `12` | y (`gps_int`) | S, A, D |
| `lte.gps.move` | `get lte.gps.move` / `set lte.gps.move <m>` | 10..20000 metres. `Err - 10..20000` | `200` | y (`gps_move`) | S, A, D |
| `lte.gps.mesh` | `get lte.gps.mesh` / `set lte.gps.mesh off\|coarse` | `Err - off\|coarse` | `coarse` | y (`gps_mesh`) | S, A, D |
| `lte.gps.grid` | `get lte.gps.grid` / `set lte.gps.grid <m>` | 100..50000 metres. `Err - 100..50000` | `1000` | y (`gps_grid`) | S, A, D |
| `lte.gps.last` | `get lte.gps.last` / `set lte.gps.last -` | `get` is the RAM summary, or `(none)`. Exact text for S, D, and A. `set -` clears that RAM summary only. Any other value is `Err - read only`. `fix_lat` / `fix_lon` stay | `(none)` | n | S, A, D |
| `lte.clock.auto` | `get lte.clock.auto` / `set lte.clock.auto on\|off` | `Err - on\|off`. `on`: a modem GNSS fix (any 2D/3D `+QGPSLOC` with a date) sets the mesh clock when it is unset (before 2025) or off by more than 60 s; with no fix, modem network time (`+QLTS` / `+CCLK`, year 2025 or later) sets it only when unset. A clock set by hand this boot (`clock sync`, `time`) is not changed by GPS. Logs `lte: clock set from GPS` / `from network` | `on` | y (`clock_auto`) | S, A, D |
| `lte.timeout` | `get lte.timeout` / `set lte.timeout <sec>` also `lte timeout <sec>` | 1..180 seconds. `Err - 1..180` | `10` | n | S, A, D |
| `lte.idle` | `get lte.idle` / `set lte.idle <sec>` also `lte idle <sec>` | 10..600 seconds. `Err - 10..600` | `600` | n | S, A, D |
| `lte.push` | `get lte.push` / `set lte.push on\|off` | Listen for a Hologram cloud-message UDP nudge while the modem is registered. Default on. The modem is already on, so this adds no extra idle current. `Err - on\|off`. Dashboard: `Err - not allowed remotely` | `on` | y (`push=off` only; omitted when on) | S, A |
| `lte.push.port` | `get lte.push.port` / `set lte.push.port <port>` | 1024..65535. `Err - 1024..65535`. Dashboard: `Err - not allowed remotely` | `4010` | y (`push_port` only when not 4010) | S, A |
| `lte.ota.url` | `get lte.ota.url` / `set lte.ota.url <url>\|-` | https, 12..255, no space, quote, or control byte. Empty or `-` returns to the channel URL. `get` is `(default) <url>` or the override. Longer than 159 characters: `url <n> chars` (USB serial also prints the full URL). `Err - https only`. A dashboard job is `Err - not allowed remotely` | beta manifest URL | y (`ota_url`, empty means default) | S, A |
| `lte.ota.channel` | `get lte.ota.channel` / `set lte.ota.channel beta\|stable` | Used only when `lte.ota.url` is empty. `Err - beta\|stable`. A stored value other than `stable` loads as `beta`. A dashboard job is `Err - not allowed remotely` | `beta` | y (`ota_channel`) | S, A |
| `lte.ota.minv` | `get lte.ota.minv` / `set lte.ota.minv <mV>` | 3300..4300, stored and ignored. `Err - 3300..4300` | `3900` | y (`ota_minv`) | S, A, D |
| `lte.ota.pubkey` | `get lte.ota.pubkey` / `set lte.ota.pubkey <64 hex>\|default\|-` | `default` or `-` clears the override. `none` is `Err - key required` and does not change the key. Bad hex is `Err - 64 hex chars`. `get` is `default ed25519 <8 hex>...` or `override ed25519 <8 hex>...`. A dashboard job is `Err - not allowed remotely` | built-in `2f25da45e0c184d1e6540f9386d87bfea9515612e05ba493276385072bbc9f47` | y (`ota_pub` only when overridden) | S, A |
| `lte.ota.auto` | `get lte.ota.auto` / `set lte.ota.auto on\|off` | `Err - on\|off` | `off` | y (`ota_auto`) | S, A, D |
| `lte.ota.check` | `get lte.ota.check` / `set lte.ota.check <hours>` | 1..720. `Err - 1..720` | `24` | y (`ota_check`) | S, A, D |
| `lte.ota.auto.hours` | `get lte.ota.auto.hours` / `set lte.ota.auto.hours <hours>` | Alias of `lte.ota.check`. Same range and the same error. Not a separate value | `24` | y (written as `ota_check`) | S, A, D |

`/lte.cfg` also stores `ca_len`, `ca_xor`, `fix_lat`, and `fix_lon`. Those are not CLI preferences. `ca_len` / `ca_xor` record the CA bundle already uploaded to the modem. `fix_lat` / `fix_lon` are the exact GNSS store.

`/lte.cfg` is text, one `key=value` per line. It is not a packed record. Old files that still contain a `cmdpoll=` line (the setting was removed) or `sms_allow`, `sms_pass`, `sms_key`, `sms_ctr`, or `mode=sms` still load: those keys are ignored, and `mode=sms` is treated as `periodic`. A save writes `off` or `periodic` and does not write the sms keys. Unknown keys are ignored. A file without `enroll` or `loc` gets an empty enroll key and `loc` `hidden`. A leftover `cmdpoll=` line is ignored and dropped on the next save. Saves write a temp file and rename it over `/lte.cfg`.

## Enrollment

`POST /enroll` uses header `X-Enroll-Key` and a text body (`hw`, `iccid` when the modem returned one, `ver`, `build`). `hw` is the first 16 hex characters of SHA-256 over the fixed prefix `meshcore-lte-hw-v1:` followed by the 8 little-endian bytes of `NRF_FICR->DEVICEID[0]` and `[1]`. `iccid` is the digits from `AT+QCCID` with one trailing `F` dropped (18..22 digits). Success is HTTP 200 and `id=<id>\ntoken=<token>\n`. The id and token are written, read back, and only then is `enroll=` removed. The same session posts status with the new token. The prefix means the raw chip id cannot be looked up from hw. If /lte.cfg is missing at boot but /lte.cfg.tmp exists (power lost inside a save), the temp file is renamed back first.

Power loss before that rename leaves the old file, so the key is still set and a later check-in retries. Power loss after the verified write and before the key is cleared leaves `id`, `token`, and the key. A token wins: the key is not sent again, and the next successful check-in deletes it. A read-back mismatch does not clear the key and does not continue the check-in on unverified credentials. The key and the token are not printed. Logs show at most the last 4 characters of the token.

A 404 (`not found`) or a 200 that does not contain a valid id and token waits at least one hour (and at least one check-in interval). A network or save failure uses the normal 5-minute check-in backoff.

## LTE commands

Same access gate as the preferences: a non-admin mesh sender gets `Err - admin only`. **S** USB serial, **A** mesh admin, **D** dashboard `cli`.

| Command | Args | Effect | Access |
| --- | --- | --- | --- |
| `lte` / `lte help` / `lte help 1` | none | Reply page 1. USB serial also prints the long list | S, A, D |
| `lte help 2` | none | Reply page 2 (preferences, timeout, idle) | S, A, D |
| `lte help 3` | none | Reply page 3 (update, UFS, OTA prefs) | S, A, D |
| `lte status` | none | One line: mode, interval, cfg, modem, run, enroll, last, fails, next, csq, sim, cme, icc (last 4), reg. Does not power the modem. USB serial also prints the long dump, including the full ICCID | S, A, D |
| `lte simdet` | `[auto\|on\|off]` | No argument prints the pref. Otherwise stores it. Dashboard: `Err - not allowed remotely` | S, A |
| `lte test` | none | Start the modem self-test. `OK started - read result: lte last` or `Err - lte busy` | S, A, D |
| `lte test scan` | none | Self-test plus `AT+COPS=?` | S, A, D |
| `lte gps` | none | Bench GNSS, up to 5 min, any fix | S, A, D |
| `lte gps auto` | none | One auto-location now (300 s, quality filter). Battery does not block it. A server `locate` starts the same kind of run | S, A, D |
| `lte at` | `<cmd>` | Raw AT, using the current timeout. A command that asks for GNSS position is S, D, or A only (`Err - position is serial/LTE only` otherwise) | S, A, D |
| `lte at!` | `<sec> <cmd>` | Raw AT with timeout 1..180 s. Same position rule. `Err - lte at! <sec> <cmd>` | S, A, D |
| `lte timeout` | `<sec>` | Set the default AT timeout, 1..180 s (also `set lte.timeout`). Not saved. `Err - 1..180` | S, A, D |
| `lte idle` | `<sec>` | Set the AT-session idle, 10..600 s (also `set lte.idle`). Not saved. `Err - 10..600` | S, A, D |
| `lte off` | none | Removed. Reply `Err - LTE stays on (lte off removed)`. The modem stays on. `lte.mode off` still only stops the check-in timer | — |
| `lte abort` | none | Stop test, check-in, GPS, AT, or OTA. The modem stays on. `Err - nothing running` when already idle | S, A, D |
| `lte checkin` | none | Queue one HTTPS check-in. Also starts enroll when an enroll key is set and there is no token. `Err - mode off`, `Err - not configured`, or `Err - lte busy` | S, A, D |
| `lte last` | none | Page 1 of the last test, GPS, AT, or user check-in | S, A, D |
| `lte last` | `<n>` | Page n. `Err - page` when n is not a number. `Err - page 1..m` when it is out of range | S, A, D |
| `lte ver` | none | Fork name, semver, seq, build id, board, `ota=1` | S, A, D |
| `get lte` | none | Short line: `m=<mode> i=<sec> v=<mV> id=<id> modem=<Registered\|Searching\|No SIM\|Error>` | S, A, D |
| `lte update check` | none | Fetch the manifest and compare. Does not take `force` | S, A, D |
| `lte update start` | none | Download and flash when `seq` is newer. `lte.ota.minv` does not block it | S, A, D |
| `lte update start` | `force` | Also allow a missing or older `seq`. Same `seq` stays `update: current`. Dashboard and any other remote non-admin get `Err - serial only` | S, A |
| `lte update status` | none | Phase, result, flash record, `pub=default\|override`, `auto=on\|off` | S, A, D |
| `lte update auto` | none | `auto=<on\|off> check=<hours> last=<result>` | S, A, D |
| `lte update abort` | none | Stop before the flasher. `Err - nothing running` or `Err - flashing` | S, A, D |
| `lte update clear` | none | Delete `UFS:ota.bin` and `UFS:ota.sha` | S, A, D |
| `lte update local` | `[sha256] [ufs-name]` | Bench-flash a file already in the modem. No signature. `Err - serial only` when remote. `Err - sha256` when the hex is not 64 digits | S |
| `lte ufs put` | `<name> <size>` | Upload into the modem filesystem. `Err - serial only`, `Err - bad name`, `Err - bad size` | S |
| `lte ufs ls` | none | List the modem filesystem. Reply `OK - read: lte last` | S |
| `lte ufs rm` | `<name>` | Delete one modem file. `Err - bad name` | S |

`get lte.<name>` and `set lte.<name>` are the preference rows above, not extra commands. An unknown `lte ...` is `Err - unknown, try: lte help`. An unknown preference is `Err - unknown lte key`.

## Upgrading from stock MeshCore

A RAK4631 already running a stock MeshCore repeater can take this firmware over USB DFU and keep its identity. Checked against the stock repeater v1.19.0 sources (`repeater-v1.19.0`) and against this tree:

| File | What it holds | First boot of this firmware |
| --- | --- | --- |
| `/_main.id` | 96 bytes: 32-byte ed25519 public key, then 64-byte private key. `IdentityStore` with directory `""` and name `_main` (nRF52 `InternalFS` in `main.cpp`) | Loaded. A new keypair is created only when this file is missing |
| `/prefs.json` | Node name, admin / guest / read-only passwords, owner, advert timing, lat/lon, radio, bridge, gps, repeat, room, power, custom. MeshCore `ConfigSerializer` text with unquoted keys (`{name:"Hilltop",radio:{freq:868.0}}`), not RFC JSON. The key list matches stock repeater v1.19.0 | Loaded. Unknown well-formed keys are skipped. Missing keys keep the firmware defaults. A bad token stops the rest of the file; it does not delete the identity |
| `/com_prefs` | Older 1.1x binary prefs. `loadPrefsInt` reads the stock layout through `cad_enabled` (byte 294) and then writes `/prefs.json`. The old file is left in place (the remove is commented out) | Used only when `/prefs.json` is absent. `radio_fem_txgain` is not in that binary record, so it stays at the firmware default (`0`), the same as stock |
| `/s_contacts` | ACL. Each record is 32-byte pubkey, 1 permission byte, 4-byte `sync_since`, 2 unused, 1 path length, 64-byte path, 32-byte secret (the secret is recalculated) | Loaded. A missing file is an empty ACL, not a wiped identity |
| `/regions2` | 3 reserved bytes, default id, home id, wildcard flags, next id, then records of id, parent, 31-byte name, flags, 128-byte pad | Loaded. This image does not define `DEFAULT_FLOOD_SCOPE_NAME`, so a missing file does not create a region |
| `/lte.cfg` | LTE and OTA preferences only | Created on the first `set` that saves. Missing file means the LTE defaults (including `lte.ota.check` 24 and auto off). Stock firmware does not open this file |

Nothing in the check-in code renames, reformats, or deletes `/_main.id`, `/prefs.json`, `/com_prefs`, `/s_contacts`, or `/regions2`. `erase` on USB serial is still the only command that formats the filesystem, and it is not run at boot.

`GPS_GUARD` is not defined for this repeater, same as the RAK4631 repeater build. `gps.fence` and `gps.guard` are compiled out of `NodePrefs`. If a file from a build that did define `GPS_GUARD` contains those two keys, they are skipped and the other fields still load. A later prefs save rewrites `/prefs.json` without them.

Flashing back to stock keeps `/_main.id`, `/prefs.json`, `/s_contacts`, and `/regions2`. Stock never reads `/lte.cfg`, so the identity and the MeshCore settings stay and the LTE file is ignored.

`test/test_stock_upgrade` writes a v1.19-shaped `/prefs.json` in that unquoted serializer form (plus unknown keys such as `gps.fence`, `gps.guard`, and a future key), a `/_main.id` in the Stream order (public key then private key), an ACL record, and a region file, then runs `ConfigSerializer::loadSerial` (the call `CommonCLI::loadPrefs` makes) plus that identity read. The public key, name, passwords, and radio settings survive, including when `/lte.cfg` is present and when the only prefs file is `/com_prefs`. Flashing back is the same files with `/lte.cfg` left unread.

## Location

BG77 GNSS (`AT+QGPS`) shares the modem with LTE. GPS and HTTPS never overlap: one phase machine, `AT+QGPSEND`, then the modem stays up and the 3V3_S bias goes low. `lte status` `run=` is `gps` during an auto run. A check-in that becomes due while GPS is running waits until Idle.

The exact fix never goes out in mesh adverts. It lives in an LTE-only store (`fix_lat` / `fix_lon` in `/lte.cfg`, six decimal places, written when a new exact fix is accepted). Check-in JSON, USB serial, a dashboard `cli` job, and an authenticated mesh admin login may show it. Mesh adverts and `get lat` / `get lon` only ever see a coarse cell or a location the owner typed with `set lat` / `set lon`. Guest, read-only, and read-write telemetry stay on that coarse node location. An admin `GET_TELEMETRY` reply can add the cached exact fix on channel 115 (below). The subscription push does not.

### Coarse grid

`lte.gps.mesh` defaults to `coarse`. `off` never calls the location hook, so node lat/lon and the advert stay as they are (including a hand-typed pin).

`coarse` snaps the exact fix to the center of a fixed grid. There is no random offset. `lat` step is `grid_m / 111320` degrees. Longitude step is that step divided by `max(cos(snapped latitude), 0.01)`, so it is the same for every point in one latitude row and it stays finite at the poles. Latitude is clamped to ±90 and longitude is wrapped into ±180. Every fix inside one cell produces the same coarse point, so averaging repeated mesh adverts does not recover the exact position.

The movement check (`lte.gps.move`, boot always accepts) compares the new exact fix with the stored exact fix. On accept the exact store is updated and saved. The mesh is updated only when `lte.gps.mesh` is `coarse` and the new cell center differs from the current node location (1e-6 degrees). That save also flood-adverts once (`sendSelfAdvertisement(1500, true)`). The same cell does not save prefs and does not advert. A hand-typed `set lat` / `set lon` stays until an accepted fix whose cell center differs from that pin. A typed pin that is not already the cell center is replaced on the next accepted fix, because it is not within 1e-6 degrees of the center.

A published cell still tells the mesh which area the node is in. With the default 1000 m grid that area is about 1 km across. The advert changes only when the node enters a new cell.

### Who sees the exact fix

| Channel | Exact fix |
| --- | --- |
| Check-in JSON (`lat` / `lon`) | only when `lte.loc` is `precise` (exact) or `coarse` (0.01 deg). `hidden` sends none |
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
| 110 | Analog Input (2) | RSSI from the last valid CSQ or QCSQ | dBm, `-113 + 2×CSQ`, 0.01 resolution (integer dBm is exact). Same cache as `lte status` `csq=`. Omitted when CSQ is 99 or outside 0..31 |
| 111 | Digital Input (0) | Modem state | `3` Registered, `4` Searching, `5` No SIM, `6` Error. `0` Off is not sent while a power-on retry is pending (that case is `6`). `1` and `2` are no longer sent. Old profile labels still say 0 Off, 1 On (idle), 2 Running |
| 112 | Generic Sensor (100) | Seconds since the last successful check-in | unsigned seconds. Omitted until the first success this boot. Float32 encoding, exact through 2^24 s. Lost on reboot |
| 113 | Digital Input (0) | Consecutive check-in failures | count 0..250, cleared on success. RAM, this boot |
| 114 | — | not sent | The battery gate is gone. Channel 114 is no longer encoded. `lte.minv` does not gate LTE work |
| 115 | GPS (136) | Exact cached GNSS fix | lat/lon in degrees at 0.0001°, altitude in metres at 0.01 m. Altitude 0 when this boot has not stored one. Omitted when the exact fix is missing or invalid. Mesh adverts stay coarse |

The whole block is one unit. Unknown CSQ, a missing check-in, and an invalid fix are left out first; if what remains does not fit, none of the LTE channels are added.

The CayenneLPP object is `MAX_PACKET_PAYLOAD - 4` bytes (180). The reply is a 4-byte tag plus that buffer. A direct `createDatagram` accepts at most 167 bytes of plaintext (2-byte MAC plus up to 15 bytes of block padding). A zero-hop `createPathReturn` accepts at most 161 bytes (`path + extra + 5` against `MAX_PACKET_PAYLOAD - 2 - 16`). The LTE block is appended only when it fits in the tighter of those caps and in the free LPP bytes: 157 LPP bytes when the buffer is empty, less whatever voltage and sensors already used. A full block is 27 bytes (RSSI 4, modem 3, age 6, failures 3, GPS 11). A longer flood path can still make `createPathReturn` drop the whole reply; that limit already applied to sensor telemetry.

### Auto-location

Default **on**, independent of `lte.mode` (Off / unconfigured still take GPS fixes). First run is after the boot check-in, or `kBootDelayMs+30s` (90 s) if check-ins are off or unconfigured. Kind **BOOT** always accepts a valid exact fix. Later runs are **PERIODIC** (120 s timeout): accept only if there is no stored exact fix or the exact fix moved more than `lte.gps.move` metres (haversine, R=6371000). Interval `0` means boot fix only. Battery voltage does not skip a run. Failures (no fix, poor fix, QGPS/modem fail, abort) retry in 1 h, at most 3 consecutive retries, then the normal interval.

Auto-location accepts a fix only with HDOP ≤ 5.0 and sats ≥ 4 (and all 11 `+QGPSLOC` fields). Bench `lte gps` still accepts any parseable fix and stores it as the exact fix, but it does not move the mesh. `lte gps auto` and a server locate use a 300 s timeout and the same accept rules. When `lte.gps` is off, explicit locate still runs and can refresh the exact store, but does **not** write node lat/lon.

`lte abort` cancels an auto run (`aborted` in `get lte.gps.last`), leaves the modem on, and schedules a retry.

### Check-in JSON

`buildStatusJson` adds self-describing keys when they mean something. `lte.loc` (default `hidden`) decides whether coordinates leave the node. `hidden` omits `lat`, `lon`, `loc_src`, `loc_hdop`, `loc_sats`, and `loc_age_s`. A locate request still runs the GNSS fix; the follow-up check-in just does not send the coordinates. `coarse` sends `loc_src` and lat/lon rounded to 0.01 degrees, half away from zero, two decimal places, and omits hdop, sats, and age. `precise` is the previous 6-decimal output, including fresh hdop, sats, and age. Manual stored coordinates follow the same policy. Rounding is `lteLocFormatDeg` in `LocPolicy.h`.

| Key | Type | When |
| --- | --- | --- |
| `loc_src` | string | `coarse` or `precise`: `gps` (exact fix in the LTE store, including one reloaded from `/lte.cfg`), `manual` (prefs node lat/lon, not 0/0), or `none`. Omitted when `lte.loc` is `hidden` |
| `lat`, `lon` | number | With `loc_src` `gps` or `manual`. `precise`: 6 decimals. `coarse`: 0.01 deg. Omitted for `hidden` and when `loc_src` is `none` |
| `loc_hdop` | number | 1 decimal. `precise` only, and only after a fix taken this boot |
| `loc_sats` | number | `precise` only, after a fix taken this boot |
| `loc_age_s` | number | seconds since that fix. `precise` only. Omitted after reboot until a new fix |
| `loc_mesh` | string | always: `coarse` or `off` |
| `loc_res` | string | last auto-location: `ok` `moved` `unchanged` `nofix` `poor` `lowbatt` `modem` `off` `aborted` (omit if no run yet) |
| `loc_req` | string | `server` on the follow-up check-in that answers a locate request |
| `int` | number | check-in interval in seconds, when it fits the 960-byte JSON buffer |
| `iccid` | string | full digits cached from `AT+QCCID` (one trailing `F` dropped), when known and when it fits. The mesh `lte status` reply shows only the last 4. USB serial prints the full digit string as soon as it has been read |

`loc_res` `ok` / `moved` means the exact fix was accepted (boot, or it moved by more than `lte.gps.move`). When `lte.gps.mesh` is `coarse`, that is also when the cell was published. When mesh is `off`, `ok` / `moved` means only the exact store was updated. `unchanged` means the fix was not accepted, or the coarse cell did not change. `off` means `lte.gps` is off: a locate can still refresh the exact store and does not write node lat/lon. After a reboot the persisted exact fix is `loc_src` `gps` without `loc_hdop`, `loc_sats`, or `loc_age_s` until the next fix.

Wake codes: `0` timer, `1` boot, `3` locate follow-up. Code `2` is retired and is not sent.

### Server locate

Worker command `locate` (aliases `gps`, `loc`) in the check-in response. Ack `locate queued`, or error `rate limit`. When the phase is Idle the modem (already on) starts a 300 s LOCATE run. Success or failure arms a follow-up check-in (`gForceCheckin`, wake `3`, `loc_req`). A locate request less than 300 s after the previous locate run ended is `rate limit`. Not accepted as `cli lte gps auto`.

---

## Pin map

Arduino pin = nRF port via `variants/rak4631/variant.cpp` `g_ADigitalPinMap` (0–31 = P0.00–P0.31, 32–47 = P1.00–P1.15).

| Signal | nRF / Arduino | Source | Status |
| --- | --- | --- | --- |
| WIS_PWRKEY | P0.17 / `WB_IO1` (17) | [RAK5860 DS](https://docs.rakwireless.com/product-categories/wisblock/rak5860/datasheet/) pin 29 WIS_PWRKEY, Active High, on 500–1000 ms, off 650–1500 ms. [RAK4631 Zephyr pinout](https://docs.zephyrproject.org/latest/boards/rakwireless/rak4631/doc/index.html) IO connector pin 29 = IO1 = P0.17. `variant.h:44`. Code pulse 800 ms on / 1000 ms off. | **VERIFIED** (doc + code) |
| nRF TX → BG77 RX | P0.16 / `PIN_SERIAL1_TX` (16) | Zephyr: IO pin 33 TXD1 = P0.16 UART1_TX. RAK5860 pin 33 WIS_TX = BG77 MAIN_RX. `variant.h:127`. 115200. | **VERIFIED** (doc + code). Baud is Quectel/RAK example default, not a number in the RAK5860 DS table. |
| nRF RX ← BG77 TX | P0.15 / `PIN_SERIAL1_RX` (15) | Zephyr: IO pin 34 RXD1 = P0.15. RAK5860 pin 34 WIS_RX = BG77 MAIN_TX. `variant.h:126`. | **VERIFIED** (doc + code) |
| 3V3_S / GNSS bias | P1.02 / `WB_IO2` (34) | RAK5860 DS: “3V3_S is controlled by IO2 of WisBlock (P1.02 of NRF52840)” and must be HIGH for the active GNSS antenna. [RAK19007 DS](https://docs.rakwireless.com/product-categories/wisblock/rak19007/datasheet/): IO2=1 turns 3V3_S on. `variant.h:45`. Held LOW except during `lte gps`. | **VERIFIED** (doc + code) |
| WIS_DISABLE | P0.21 / `WB_IO3` (21) | RAK5860 pin 31 WIS_DISABLE. Zephyr IO pin 31 = IO3 = P0.21. `variant.h:46`. Not driven (Hi-Z). Function (RF mute vs something else) is not described in the DS comment table. | Pin **VERIFIED**. Function **UNVERIFIED** |
| WIS_RI | P0.24 / `WB_I2C2_SDA` (24) | RAK5860 pin 35 WIS_RI. Zephyr IO pin 35 = I2C2_SDA = P0.24. `variant.h:55`. The pin is not armed by this image. The driver detaches the interrupt on power-on and shutdown. Polarity (active-low) is a guess. | Pin **VERIFIED** (connector numbers). Polarity **UNVERIFIED** |
| Battery ADC | P0.05 / `PIN_VBAT_READ` | `variant.h` PIN_A0=5, `RAK4631Board::getBattMilliVolts()`. | **VERIFIED** (code) |

SX1262 uses Arduino 37–47 (`SX126X_POWER_EN`, NSS, DIO1, BUSY, SPI). No overlap with IO1/IO2/UART1. LEDs are P1.03/P1.04. `initVariant()` only touches LEDs. `RAK4631Board::begin()` does not drive IO1/IO2 (the IO2-high constructor is `#ifdef ETHERNET_ENABLED` only). `PIN_GPS_1PPS` is 17 (same as IO1); GPS is compiled out (`-UENV_INCLUDE_GPS`).

---

## AT commands used

| Command | Where | Status |
| --- | --- | --- |
| `AT`, `ATE0`, `AT+CFUN=1`, `AT+CPIN?` | bring-up / `lte test` / `lte at` / OTA | After every power-up, and again at the start of check-in, enroll, OTA, and `lte test`, `AT+CPIN?` is polled every 1.5 s for up to 20 s before TLS or HTTP. `+CPIN: READY` continues. `AT+QINISTAT` bit 0 (CPIN ready) also counts as ready. `SIM PIN` / `SIM PUK` fail as `sim pin` / `sim puk` (no PIN is sent). CME 10, 13, 14, and `NOT READY` stay inside the window, then `sim missing` or `sim not ready`. `lte at` reports the wait in `lte last` and still sends the typed command if the gate times out. No 180 s registration hunt on a missing SIM. `lte gps` does not send `AT+CPIN?` |
| `AT+QSIMDET?`, `AT+QSIMSTAT?`, `AT+QINISTAT`, `AT+QCCID` | bring-up / `lte test` | CME 13 and CME 14 are retried (1.5 s, three more tries). A `QCCID` error is recorded as `iccid: cme 13` and does not fail the check-in. The last good ICCID stays cached with its read time. `AT+QSIMDET=0,0` takes effect after reboot; the firmware sends `AT+CFUN=1,1` once per session when the pref says to clear detection |
| `AT+CFUN=1,1` | `lte modem reset` and SIM-detect clear | Modem reboot. The firmware waits for `RDY` or an AT answer (30 s) and then one PWRKEY cycle. The next power-on waits at least 3 s after `POWERED DOWN` or the off pulse |
| `ATI`, `AT+QGMR`, `AT+GSN` | `lte test` | Quectel identification / IMEI. |
| `AT+QCFG="iotopmode"`, `"band"`, `"nwscanseq"` | `lte test` (query) | Quectel. Check-in still *sets* Cat-M1 scan as before. |
| `AT+CFUN?`, `AT+CSQ`, `AT+QCSQ` | test / check-in | Quectel. |
| `AT+COPS=?` | `lte test scan` only, ~180 s | Needs RF. No-SIM may error. |
| `AT+CMEE=2`, `AT+QGPSCFG="outport","none"`, `"priority",0`; `AT+QGPS=1` (up to 5 tries); `AT+QGPSLOC=2` for 5 min; `AT+QGPSEND` | `lte gps` | Quectel GNSS. CME 504 / session ongoing = already on. CME 516 = not fixed yet. CME 505 restarts QGPS. |
| `AT+QPOWD=1` | not sent | A session ends with the modem up. An unexpected `POWERED DOWN` starts the on-pulse again. |
| `AT+CTZU=1`, `AT+QLTS=2`, `AT+CCLK?` | before every HTTPS session when `lte.tls verify` | Network time. Year must be 2025 or later. Three `QLTS` tries, then `CCLK`. Otherwise the session stops with `tls: no valid time` and no HTTP request is sent |
| `AT+QFLST` / `AT+QFDEL` / `AT+QFUPL="UFS:cacert.pem"` | same | Upload the flash CA bundle only when the UFS size or the stored length/XOR-16 does not match |
| `AT+QSSLCFG` sslversion 4, ciphersuite `0xFFFF`, seclevel 1, cacert `UFS:cacert.pem`, ignorelocaltime 0, sni 1 | every HTTPS session | Any error fails the session (`tls: sslcfg` / `tls: cacert` / `tls: ctzu`). `lte.tls off` uses seclevel 0 and ignorelocaltime 1, and skips the clock and the CA file |
| `AT+QHTTPCFG` contextid, sslctxid, requestheader, responseheader 1 | check-in and OTA | Response headers are on so a 3xx `Location` can be read. Check-in keeps custom request headers. OTA sets requestheader 0. Redirects are followed in firmware (up to 3, https only). Native QHTTPCFG redirect is not used |
| `AT+QHTTPURL=<len>,80` | check-in and OTA | URL buffer is 2048 bytes. `ERROR` on a URL longer than 255 characters is `Err - redirect url too long` |

---

## Firmware OTA (no extra flash)

The LTE image compiles this path (`-D LTE_OTA=1`, board name `RAK_4631_repeater_lte`). RAM is 256 KB and the app is about 487 KB, so the image is not staged in RAM. The BG77 keeps it in `UFS:ota.bin`. The nRF verifies it, then a RAM-resident flasher streams it page by page into internal flash.

No OTA setup is required. The image embeds the release public key `2f25da45e0c184d1e6540f9386d87bfea9515612e05ba493276385072bbc9f47` and, when `lte.ota.url` is empty, fetches the rolling beta manifest:

```
https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/beta/rak-lte.manifest
```

`get lte.ota.url` prints `(default)` plus that URL. `lte.ota.channel` is `beta` or `stable` (default `beta`). `stable` uses the same path with `stable` in place of `beta`. An explicit `set lte.ota.url` wins over the channel. `set lte.ota.url -` (or an empty set) returns to the channel default. GitHub's `releases/latest` skips prereleases, so this firmware does not use it. There is no stable channel yet. Everything published so far is beta.

### Manifest

Key=value lines, `#` comments, LF or CRLF. Unknown keys are ignored. Required:

```
board=RAK_4631_repeater_lte
version=<string, 1..31 chars>
build=<git short sha>
size=<decimal bytes>
sha256=<64 lowercase hex>
url=<https url of the raw app .bin, max 255>
seq=<uint32, monotonic>
sig=<128 lowercase hex>
```

`url=` is at most 255 characters. `seq` is optional in the file. When it is present it is part of the signed message. `sig` is optional in the file format and required by `lte update check` and `lte update start`. `board` must match the compiled env. `4096 < size <= 0xC7000`. The signature is not over the raw file bytes. Firmware and `make-ota-manifest.py` both sign this canonical message, built from the parsed fields (order, comments, whitespace, and CRLF do not matter):

```
rak-lte-ota-v1
board=<board>
version=<version>
build=<build>
size=<decimal>
sha256=<64 lowercase hex>
url=<url>
seq=<uint32>
next_pub=<64 lowercase hex>
```

Each line ends with `\n`. The `seq=` line is omitted when the manifest has no `seq`, and `next_pub=` is omitted when that field is absent, so an older manifest still verifies. When both are present, `seq` comes first. The `sig=` line is not part of the message. Any change to a signed field changes the message. `version` is the fork semver (`1.0.0-beta.1`), shown in `update: current` and `update: available`. Offer and apply decisions use `seq`, not a string compare of `version`.

`seq` is compared with `FW_OTA_SEQ`, which `build_id.py` sets from `git rev-list --count HEAD` (0 if git does not answer). A manifest is offered only when `seq` is greater than that count. The same `seq` is `update: current` even if the hash differs, and `force` does not reinstall it. A smaller `seq` is `update: err downgrade`. A manifest with no `seq` is `update: err no seq` for `lte update check`, `lte update start`, and auto-update. `lte update start force` (USB serial or authenticated mesh admin only) skips the missing-`seq` and downgrade gates, then downloads only when the hash differs. It still requires the signature, the board, the size, and the battery. Auto-update cannot force.

The production signing seed stays offline. This repo does not name a key path and the tests use a throwaway key only. `tools/rak-lte/ota-keygen.py` is for those tests. A release manifest is signed with the offline seed whose public half is the built-in key above.

```sh
python3 tools/rak-lte/make-ota-manifest.py firmware.bin \
  --build abcdef01 \
  --url https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/v1.0.0-beta.1/RAK4631_repeater_lte-1.0.0-beta.1.bin \
  --key <seed-file-on-the-signing-machine> \
  -o rak-lte.manifest

python3 tools/rak-lte/make-ota-manifest.py rak-lte.manifest --verify 2f25da45e0c184d1e6540f9386d87bfea9515612e05ba493276385072bbc9f47
```

`--version` defaults to `FORK_VERSION` in `variants/rak4631/platformio.ini` (`1.0.0-beta.1`). `--seq` defaults to `git rev-list --count HEAD` (0 if git fails, with a warning on stderr). `--no-seq` omits the field. `--next-pub <64 hex>` adds the optional rotation field. `--url` is required and is capped at 255 characters. The manifest is stdout (or `-o`). A short release recipe is printed on stderr. The script never prints a seed. Without `--key` the manifest is unsigned, and the device rejects it.

`firmware.bin` is the PlatformIO app image (vector table at byte 0, not a full-chip dump). The script checks the stack pointer, the reset vector, and the size, and prints the lowercase SHA-256.

`set lte.ota.pubkey <64 hex>` stores an override. `get` shows `override ed25519` plus 8 hex digits. `set lte.ota.pubkey -` or `default` returns to the built-in key. `none` is `Err - key required`. An empty `ota_pub` line in an old `/lte.cfg` loads as the built-in key. A stored 64-hex `ota_pub` stays an override. New prefs (`tls`, `ca_len`, `ca_xor`, `ota_auto`, `ota_check`, `ota_channel`) are written with the OTA lines. A file that lacks them still loads. An old `ota_auto_h` line is read as `lte.ota.check` and is not written back. Legacy `sms_allow`, `sms_pass`, `sms_key`, and `sms_ctr` lines are ignored and are not written back.

Optional `next_pub=<64 hex>` is part of the signed message. When that manifest verifies and the image is about to be flashed, the device stores it as the pubkey override (or clears the override when `next_pub` is the built-in key). A flash that fails after that save leaves the override in place. `set lte.ota.pubkey default` restores the built-in key so the same manifest can be retried. Check-only jobs do not rotate the key.

### Making a release the RAK accepts

Version scheme: `FORK_VERSION` is a semver prerelease, currently `1.0.0-beta.1`, set in the LTE env of `variants/rak4631/platformio.ini`. `FW_OTA_SEQ` is the monotonic downgrade counter (`git rev-list --count HEAD`). The manifest `version` field is the semver. The node applies an image only when `seq` is newer.

Beta (the only channel today):

1. Tag a prerelease `v1.0.0-beta.1` (the tag is `v` plus `FORK_VERSION`). Its assets are `RAK4631_repeater_lte-1.0.0-beta.1.bin` (raw `firmware.bin`), the matching `.zip` and `.uf2`, and a signed `rak-lte.manifest` whose `url=` points at that immutable `.bin` (`.../releases/download/v1.0.0-beta.1/RAK4631_repeater_lte-1.0.0-beta.1.bin`).
2. Keep a rolling prerelease tag `beta`. Its only asset is `rak-lte.manifest`, replaced on each beta. That file is what an empty `lte.ota.url` fetches. Do not use `releases/latest`.
3. `seq` in the manifest must be greater than the running `FW_OTA_SEQ`.

Future stable: the same two-step shape with tag `stable` and `set lte.ota.channel stable`. Do not publish a stable tag until there is a stable release.

GitHub release assets answer `302` with a `Location` on `release-assets.githubusercontent.com` that is about 1.4 KB. The firmware turns on response headers, parses the status line and the `Location` header (the name is case-insensitive), and follows up to 3 redirects. Only `https` is accepted. `http` and any other scheme fail. `301`, `302`, `303`, `307`, and `308` are followed. The next URL is sent with `AT+QHTTPURL=<len>,80`. The buffer is 2048 bytes, static, shared with check-in.

If the BG77 returns `ERROR` for a URL longer than 255 characters, the job stops with exactly `Err - redirect url too long`. Fallback: host the manifest and the image on `raw.githubusercontent.com` or GitHub Pages. Those hosts do not redirect, and their chain ends at ISRG Root X1, which is already in the bundle. A check-in redirect whose path plus headers do not fit the 1400-byte request buffer fails the same way.

`AT+QHTTPREADFILE` is used for the image with response headers enabled. This build assumes the modem stores the body only. If a future BG77 firmware stores the headers in the file, `AT+QFLST` size will not match the manifest and the update fails closed before any flash write. The large body is not fetched a second time.

`.github/workflows/release.yml` builds on a `v*` tag, signs with the offline seed from the GitHub `release` environment, publishes the versioned prerelease, and replaces `rak-lte.manifest` on the `beta` tag. It does not print the seed.

### TLS certificate check

Every HTTPS request (check-in worker, manifest, image, and the redirect target) uses SSL context 1. The bundle is generated by `tools/rak-lte/make-ca-bundle.py` into `examples/simple_repeater/lte/CaBundle.h` (flash, `const`). Subjects, from this machine's trust store:

- USERTrust ECC Certification Authority
- ISRG Root X1
- GTS Root R4
- GlobalSign Root CA
- ISRG Root X2

Before the first request of a session the firmware compares `AT+QFLST` size and the length/XOR-16 stored in `/lte.cfg` with the bundle. `AT+QFUPL` runs only when the file is missing or different. Then, when `lte.tls` is `verify`:

1. `AT+CTZU=1`
2. `AT+QLTS=2`, up to three times, one second apart, then `AT+CCLK?`
3. If the year is below 2025 or the clock cannot be read, the session stops with `tls: no valid time`. No HTTP request is sent.
4. `AT+QSSLCFG="sslversion",1,4`, `"ciphersuite",1,0xFFFF`, `"seclevel",1,1`, `"cacert",1,"UFS:cacert.pem"`, `"ignorelocaltime",1,0`, `"sni",1,1`

Any of those commands failing closes the session. `set lte.tls off` (USB serial only) skips the clock and the CA file, sets `seclevel` 0 and `ignorelocaltime` 1, and still sets sslversion 4, ciphersuite `0xFFFF`, and SNI.

### Commands

Commands reach the device only in the check-in reply (`GET /api/dev/<id>/commands`). There is no command poll. Text messaging is not implemented. With `lte.push` on, a Hologram cloud message on the UDP listener runs that check-in immediately, so a portal update or check does not wait for the 24 h heartbeat. A telemetry read does not send AT.

### Auto-update

`lte.ota.auto` defaults to `off`. `lte.ota.check` defaults to 24 hours (range 1..720). `set lte.ota.auto.hours` is the old name and writes the same value. When auto is on, the first successful check-in after boot is due (the timestamp is RAM). Later checks wait for `lte.ota.check` hours. The manifest fetch is part of that check-in session. The modem is already on. A signed manifest whose board matches, whose `seq` is newer, and whose size is in range starts the download. `lte.ota.minv` is ignored. Anything else is recorded (`lte update auto`, and `auto=` on `lte update status`). The built-in key and the channel URL are always present, so auto-update does not wait for those prefs.

### Flow

1. `lte update check` and `lte update start` use the built-in public key, or the override, and the channel manifest URL unless `lte.ota.url` is set. Check powers the modem the same way a check-in does and HTTPS GETs the manifest (at most 1 KB) into RAM. The signature over the stored manifest is checked before anything else: a missing or bad signature is `update: err sig` (status and `lte last`). The immediate command reply stays `OK checking - read: lte update status`. Only after the signature verifies does it hash the running app from `0x26000` for `size` bytes. Result, also in `lte last`: `update: current <ver> (<build>)`, `update: available <ver> <build> <size>`, or `update: err <reason>`. Whether the image is current is the SHA-256 of those flash bytes compared to the manifest `sha256`. The manifest `build` is only a label: a firmware built from the commit before it is committed embeds the parent sha, so the ids can match while the bytes differ. The manifest `version` is shown. The apply decision is `seq`.
2. `lte update start` runs that check again, then refuses unless an update is available and preflight passes. Battery voltage is not a reason to refuse. It deletes any old `UFS:ota.bin`, downloads the bin, checks `AT+QFLST` size, and verifies the file SHA-256. Immediately before the flasher it checks the signature again, over the stored manifest, with the public key currently in RAM, and requires that manifest hash to equal the file hash. A bad signature aborts with `update: err sig` and deletes the file. A SHA mismatch deletes the file and reports `update: err sha mismatch`. A verified image with `next_pub` stores that key as the override before the jump. The modem stays on when the job ends, including on failure.
3. `lte update status` is one line: phase (`idle`, `checking`, `downloading`, `verifying N%`, `ready`, `flashing`, `done`, `err`), the last result, manifest version and size when known, the previous reboot's flasher record (`last flash: ok 487116B`, `last flash: dryrun fail p37 -> old app kept`, or `last flash: none`), `pub=default` or `pub=override`, and `auto=on` or `auto=off`. `lte update auto` adds the hours and the last auto-check result (RAM, lost on reboot).
4. `lte update abort` works until the CPU enters the flasher. `lte abort` does the same. After the jump the CLI is not running.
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
7. The RAM flasher does not send `AT+QPOWD`. `ota_ram_qpowd` is a no-op so the RAM function is still present. The next boot probes `AT` before any PWRKEY pulse, so a module that is still on is not toggled off.

### Bench test without a SIM

`lte update local` and `lte ufs` talk AT only. They do not register or open a socket.

```sh
python3 tools/rak-lte/ota-local-test.py --port /dev/ttyACM0 \
  --bin .pio/build/RAK_4631_repeater_lte/firmware.bin
```

`--no-flash` stops after the upload. The script removes `ota.bin`, uploads it with `lte ufs put` (1024-byte blocks waiting for `A`, or 256-byte writes if the modem rejects ack mode), checks the size, and warns if the Quectel XOR-16 does not match the local guess. Commands are CR only. A stray `Unknown command` from an empty line is ignored. It then sends `lte update local <sha256>`. `Err - lte busy` is retried every 2 s for about 30 s, which covers the modem hold or an AT session that is still releasing. The script follows `lte update status` until `done`, an error, or the flasher drops the USB port. After the port vanishes it polls any `/dev/ttyACM*` for up to 10 minutes (the number often changes, `ttyACM0` to `ttyACM1`), sends `lte update status` again, prints that line, and stops. `lte update local` is serial only and does not check a signature: there is no manifest on this path.

`lte ufs put` is blocking and serial-only. After `ufs: CONNECT` do not type on that port until `ufs: done <size> <xor16hex>`. The checksum is hex with no `0x` prefix (`+QFUPL: 487780,ea26`). A good upload leaves the modem on. For 180 s `lte status` shows `run=hold` so the next command waits, then the hold ends and the modem stays registered. An idle `lte at` session is released the same way. A test, a GPS poll, an AT command still in flight, or a running OTA job still returns `Err - lte busy`.

### Ranked risks

1. Power loss after page 0 is erased and before the new vectors are written leaves no bootable app. USB DFU (double-tap + UF2, or a `.zip`) is the recovery. This is the design, and it is still the highest operational risk.
2. A UF2-flashed unit keeps `bank_0_crc == 0`, so the bootloader does not CRC the new image. A torn write that still has a plausible vector table could boot. Images flashed by a `.zip` DFU get a real CRC when the settings page is writable.
3. Bootloader 0.11+ ACL-locks the settings page. If `bank_0_crc` is already non-zero, OTA refuses until one UF2 flash. ACL cannot be cleared without a reset.
4. `AT+QHTTPGET=300` / `AT+QHTTPREADFILE` timeout 300 is a guess (80 s is tight for ~500 KB on LTE-M). An immediate `ERROR` retries with 80. A timeout still fails the update; the old app is unchanged until the flasher erases page 0.
5. The QFUPL XOR-16 used by `ota-local-test.py` is a guess. The script warns and still trusts the size and the later SHA-256.
6. Ack mode (`A` every 1024 bytes) is what the BG77 documents for `AT+QFUPL` with the fourth argument 1. If that form returns `ERROR`, the firmware retries the 3-argument form and prints `ufs: CONNECT noack`. A short final block is not acked.
7. Reset does not power the modem off. The next boot's AT probe finds a module that is still up. If AT does not answer, one PWRKEY off-then-on cycle runs and always ends by powering on.
8. Each verify chunk spins the CPU, so LoRa is late for a few hundred milliseconds per page. The multi-minute HTTPS download does not spin; the modem writes UFS itself.
9. The modem draws idle current the whole time it is registered (about 20 mA), including the 180 s hold after `lte ufs put`. `lte off` is refused. `lte modem reset` reboots the modem and brings it back.
10. `AT+QHTTPURL` on this BG77 firmware may reject a URL longer than 255 characters even though the buffer holds 2048. That failure is `Err - redirect url too long`. Host the manifest and the image on `raw.githubusercontent.com` or GitHub Pages if it happens. Whether `AT+QHTTPREADFILE` with response headers stores the body only is also untested on hardware: a size mismatch fails closed.

### What the signature does

TLS verification is on by default, so the peer certificate has to chain to a root in the bundle. The ed25519 signature still authenticates the manifest: the device will not report an update or enter the flasher unless `sig` verifies with the built-in key or the override and the file hash matches the signed `sha256`. A bad signature is `update: err sig`. Verification cannot be turned off.

`seq` is the rollback check. A manifest is applied only when `seq` is greater than `FW_OTA_SEQ` (`git rev-list --count HEAD` at build time). The same count is current. An older count is `update: err downgrade` unless `lte update start force` is sent from USB serial or an authenticated mesh admin. A manifest with no `seq` is refused the same way (`update: err no seq`) by check, start, and auto-update; `force` is the only bypass, and it still will not reinstall an image whose `seq` equals the running firmware. Rotate the key with `next_pub` on a manifest signed by the current key, or with `set lte.ota.pubkey`. The bench path `lte update local` skips the signature; it is refused over the mesh (`Err - serial only`).

### Bench fixes (v1.19 LTE)

1. `lte ufs put` parsed `+QFUPL: 487780,ea26` as a decimal checksum, so `ea26` became `ufs: err parse`. The XOR-16 field is hex.
2. `lte ufs ls` stored the head `ufs: listed` and an empty body, because the `+QFLST` lines were copied and then cleared when the job finished. The listing is copied after that. `lte at AT+QFLST="UFS:*"` was already fine.
3. `lte update local` returned `Err - lte busy` right after `lte at` while `lte status` showed `run=-`. Status and the busy check now share one word. `run=hold` while the modem is held on. An idle AT session, or a hold that is no longer needed, is released without powering the modem off so the next OTA command can use it.

## Build id

`variants/rak4631/build_id.py` runs only for `RAK_4631_repeater_lte`. It passes `-D FORK_BUILD_ID=\"<id>\"`, where `<id>` is `git rev-parse --short=8 HEAD`, with `-dirty` when tracked files are dirty, or `unknown` when git does not answer. It passes `-D FW_OTA_SEQ=<n>`, where `<n>` is `git rev-list --count HEAD`, or 0 when git does not answer. It passes `-D FORK_BUILD_DATE=\"YYYY-MM-DD\"` and `-D FIRMWARE_BUILD_DATE` to the same UTC day, which replaces the hard-coded `3 Dec 2026` on this env. The LTE env also sets `FIRMWARE_NAME` to `MeshCore RAK LTE Repeater`, `FORK_VERSION` and `FIRMWARE_VERSION` to `1.0.0-beta.1`, and `MESHCORE_UPSTREAM` to `v1.19.0`. `FIRMWARE_VER_LEVEL` stays 2. Check-in JSON `fw` is the fork name, with `ver`, `seq`, and `build`. Owner-info and the UI version string use the fork semver.

## Build

From the repo root:

```sh
pio run -e RAK_4631_repeater
pio run -e RAK_4631_repeater_lte
```

nRF52 UF2:

```sh
python3 bin/uf2conv/uf2conv.py .pio/build/RAK_4631_repeater_lte/firmware.hex -c -o <out>.uf2 -f 0xADA52840
```

Linker: the LTE env uses `boards/nrf52840_s140_v6_ota.ld`. Flash origin stays `0x26000` (this board JSON still names SoftDevice S140 6.1.1, which is the address the RAK4631 Adafruit bootloader expects). RAM origin is `0x20006020` so a 32-byte NOLOAD `PERSISTENT_RAM` at `0x20006000` can hold the OTA result across `NVIC_SystemReset`. Other RAK envs keep the stock linker script. The bootloader's RAM starts at `0x20008000`.

OTA (no extra flash, in this firmware): the section above. The RAK15001 plan is still only a proposal: [OTA-OPTIONS.md](OTA-OPTIONS.md).

## Clock auto-set (`lte.clock.auto`)

The RAK4631 has no RTC battery, so the mesh clock goes back to 2024 after every reboot. With `lte.clock.auto on` (default):

- **GNSS** (`lte gps`, `lte gps auto`, boot/periodic auto-location, server or CLI locate): every parseable `+QGPSLOC` reply with a 2D/3D fix and the date field gives UTC from `hhmmss.sss` + `ddmmyy`. The clock is set when it is unset (before 2025-01-01) or more than 60 s off. A poor fix still has good time, so this runs before the HDOP/sats filter.
- **Network** (fallback): the `AT+QLTS=2` / `AT+CCLK?` replies already read before every HTTPS request (check-in and OTA). Local time minus the `±zz` quarter-hour zone = UTC. Used only while the clock is still unset; GPS always wins. Two-digit years 80..99 are 19xx, so the BG77 default `80/01/06` (no NITZ) is rejected.
- A clock set by hand this boot (`clock sync`, `time <epoch>`) is not changed by GPS unless it is still before 2025. In `GPS_GUARD` builds GPS moves a valid clock at most `GPS_GUARD_TIME_MAX_STEP` seconds.
- One serial line when the clock changes: `lte: clock set from GPS` or `lte: clock set from network`. No coordinates.
- GPS can move the clock backwards (a clock that was wrongly ahead). Other nodes may then ignore this node's adverts until its clock passes the last advert time it sent.
