# MeshCore RAK LTE Repeater

Firmware for a MeshCore LoRa repeater built on the **RAK4631** (nRF52840 + SX1262) with a **RAK5860** LTE-M/NB-IoT + GNSS module (Quectel BG77). The repeater does its normal LoRa job and, in the background, uses the cellular link to report in, take signed firmware updates and fix its own position.

This repo is only the RAK4631 + RAK5860 repeater. It has no companion, room server, sensor or other-board firmware.

**Easiest first flash:** open [flasher.mesh-utility.org](https://flasher.mesh-utility.org) in desktop Chrome or Edge, plug the RAK4631 in over USB and follow the steps. The page checks the firmware's SHA-256 before it writes anything and lists the hardware you need. You only flash over USB once: after that, updates go over LTE.

## What it does

- **LTE check-ins.** The modem stays powered and registered (about 20 mA idle). On a timer (default every hour) it posts a status JSON to a server you run over HTTPS. The server can reply with remote CLI commands. The repeater only talks to the server at its own check-in; there is no command polling. PSM, eDRX, and modem sleep come in a later release.
- **Signed OTA over LTE.** New firmware is fetched by the modem and flashed in place after an ed25519 signature check. There is no extra flash chip needed.
- **GPS auto-location.** The BG77's GNSS gets a fix at boot and every 12 hours, and updates the position only if the node moved more than 200 m. The exact position goes over LTE and to authenticated mesh admins only. Mesh adverts carry the centre of a coarse grid cell (1 km by default), or nothing.
- **Admin-only LTE telemetry.** A logged-in mesh admin who requests telemetry also gets LTE signal, modem state (Registered, Searching, No SIM, or Error), time since the last check-in, failure count, and the exact GPS fix on fixed channels 110, 111, 112, 113, and 115. Channel 114 is not sent (the battery gate is gone). Guests and read-only logins get none of it, and a telemetry request does not send AT.
- **Power.** Beta.1 uses stock MeshCore power behaviour. The powersaving preference defaults off. The BG77 is not powered down between check-ins and is not put into PSM, eDRX, or `AT+QSCLK`. `FORK_POWER_SAVING=1` only restores the old "powersaving on" default for the nRF. `FORK_MODEM_LIGHT_SLEEP=1` may send `AT+QSCLK=1` later; beta.1 leaves it at 0. `lte.minv` and `lte.ota.minv` are stored and ignored.

Status: beta (`1.0.0-beta.1`). TLS certificate check is **on** by default. Signed OTA uses the built-in release public key and the rolling beta manifest. No OTA URL or pubkey has to be set before `lte update check`. There is no stable channel yet.

## Parts / bill of materials

| Part | What it does | Where it goes | Link |
|---|---|---|---|
| RAK4631 WisBlock Core (nRF52840 + SX1262) | MCU and LoRa radio | Core slot | [RAK4631](https://store.rakwireless.com/products/rak4631-lpwan-node) |
| RAK5860 LTE-M/NB-IoT + GNSS (Quectel BG77) | LTE check-ins, OTA, GPS | IO slot | [RAK5860](https://store.rakwireless.com/products/rak5860-lte-nb-iot-extension-board) |
| RAK19007 WisBlock Base Board 2nd Gen | Base board, battery and solar charging | n/a | [RAK19007](https://store.rakwireless.com/products/rak19007-wisblock-base-board-2nd-gen) |
| RAK15001 SPI flash (GD25Q16, 2 MB) | Extra flash storage (optional) | Sensor slot A, B, C or D | [RAK15001](https://store.rakwireless.com/products/wisblock-flash-module-rak15001) |
| INA219 I2C current/voltage module (solder-on) | Solar panel voltage and current on the RAK19007 build (optional) | Wired to J12 (3.3 V, GND, SDA, SCL) next to the BME280; panel + through Vin+ to Vin- | [INA219 module](https://link.amazon/B07HgAxNn) |
| RAK16000 DC current sensor (INA219, 3 A) | Solar panel voltage and current, WisBlock version (optional) | IO slot, so only on a Dual IO base board (RAK19001 or RAK19011), since the RAK5860 uses the RAK19007's only IO slot | [RAK16000](https://store.rakwireless.com/products/rak16000) |
| BME280 environment sensor | Temperature, humidity, pressure (optional) | Generic I2C breakout wired to J12 (3.3 V, GND, SDA, SCL) | Any BME280 breakout. The WisBlock alternative is the [RAK1906 (BME680)](https://store.rakwireless.com/products/rak1906-bme680-environment-sensor), which goes in a sensor slot |
| LTE and GNSS antennas | Needed by the RAK5860 (MHF connectors) | RAK5860 | An LTE antenna and an active GPS antenna come with the RAK5860. For outdoor use there is an [LTE antenna](https://store.rakwireless.com/products/lte-antenna) (N-type) and an active [GPS antenna](https://store.rakwireless.com/products/gps-antenna-27db) (SMA). Both need an MHF pigtail adapter cable |
| LoRa antenna, outdoor (ALFA AOA-915-5ACM, 915 MHz, N-male) | LoRa antenna for an outdoor repeater (US 902-928 MHz) | On the N-female end of the pigtail below | [ALFA AOA-915-5ACM](https://link.amazon/B0iLtoBQE) |
| U.FL (IPEX) to N-female pigtail, 6 in | Connects the RAK4631's LoRa antenna connector to the N-type antenna | RAK4631 LoRa antenna connector | [N-type pigtail](https://link.amazon/B03OdlNzM) |
| WisBlock Dual IO Base Board | Base board with 2 IO slots, for the RAK5860 plus another IO module such as the RAK16000 (optional) | n/a | [RAK19001](https://store.rakwireless.com/products/rak19001-wisblock-dual-io-base-board) or [RAK19011 (with power slot)](https://store.rakwireless.com/products/rak19011-dual-io-base-board-with-power-slot) |

You also need a LiPo battery and a SIM with an LTE-M or NB-IoT data plan. Never power the board without a LoRa antenna connected.

**Slots:** the RAK19007 has one Core slot, **one IO slot** and four sensor slots (A to D). The RAK5860 takes that single IO slot, so an IO-slot module such as the RAK16000 doesn't fit next to it. No WisBlock base board has three IO slots. The most is two, on the RAK19001 and RAK19011 Dual IO base boards, which also have six sensor slots (A to F). This firmware has only been tested on the RAK19007. The pin mapping on a dual IO board (which IO slot the RAK5860 uses) has not been checked yet.

## Build

PlatformIO env: `RAK_4631_repeater_lte` (the LTE firmware). `RAK_4631_repeater` is the same repeater without LTE, and `RAK_4631_repeater_gps_power` adds GPS rail power control.

```
pio run -e RAK_4631_repeater_lte
```

The output is in `.pio/build/RAK_4631_repeater_lte/`: `firmware.zip` (DFU package), `firmware.hex` and `firmware.elf`. To make a UF2:

```
python3 bin/uf2conv/uf2conv.py .pio/build/RAK_4631_repeater_lte/firmware.hex -c -o firmware.uf2 -f 0xADA52840
```

The default LTE server URL, device id and key in `variants/rak4631/platformio.ini` are placeholders. Set the real ones on the device with the CLI (below), never in git.

## Flashing

The easiest way is the web flasher at [flasher.mesh-utility.org](https://flasher.mesh-utility.org) (desktop Chrome or Edge, USB). It does the 1200-baud reset and the serial DFU for you, and can set the name, radio, admin password, APN and LTE settings afterwards. Manual options:

- **UF2:** double-tap reset to get the `RAK4631` USB drive, then copy the `.uf2` onto it.
- **DFU over USB serial:** put the board in DFU mode (open the port at 1200 baud, or double-tap reset), then:

  ```
  adafruit-nrfutil --verbose dfu serial --package firmware.zip -p <serial-port> -b 115200 --singlebank
  ```

The build ships with the upstream default admin password. Change it right after the first flash with \`password <new_password>\`.

Settings are kept across flashes. The USB flash is only needed once (or for recovery). After the first flash, LTE updates use the built-in public key and the beta manifest URL. `set lte.ota.url` and `set lte.ota.pubkey` are overrides. `set lte.ota.url -` and `set lte.ota.pubkey default` return to those built-ins. `set lte.ota.pubkey none` is refused: verification stays on.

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

   - `lte.interval` is the heartbeat, in seconds (60 to 604800, default 86400 = 24 h). The modem stays registered. With `lte.push` on (the default), an update or check started from the portal arrives right away through the SIM.
   - `lte.loc` is optional: `hidden` (the default, keeps the location off the portal), `coarse` or `precise`.
   - The key is write-only. `get lte.enroll` only prints `set` or `(none)`.
   - `lte.url` is the built-in portal and is read-only (`get lte.url`). `lte.tls` can only be changed over USB serial. You do not need either of them for this.
4. **Check the portal.** After the reboot the repeater checks in, uses the key once to sign itself up, and then appears under **Repeaters** in the portal.

## Commands

Everything is on the USB serial console, and also over the mesh for a logged-in admin. A few to start with:

| Command | What it does |
|---|---|
| `lte status` | One-line state, including `modem=Registered` (or Searching / No SIM / Error) and `power: stock (modem always on)` when it fits. USB serial also prints that power line |
| `lte test` | Modem self-test (SIM, signal, network) |
| `lte checkin` | Queue a check-in now |
| `get` / `set lte.push` | UDP cloud-message listen while registered (default on). Serial or mesh admin. `lte.push.port` is 1024..65535, default 4010 |
| `lte gps auto` | Run one auto-location fix now |
| `get lte.gps.last` | Last fix (exact for serial and admin, coarse otherwise) |
| `get lte.url`, `set lte.id`, `set lte.token`, `set lte.apn` | Built-in check-in server (read-only) and SIM settings |
| `ver` | `MeshCore RAK LTE Repeater 1.0.0-beta.1 build <sha8> (<YYYY-MM-DD>) based on MeshCore v1.19.0` |
| `lte ver` | `MeshCore RAK LTE Repeater 1.0.0-beta.1 seq <n> build <sha8> board RAK_4631_repeater_lte ota=1` |
| `get lte.ota.url` | `(default) https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/beta/rak-lte.manifest` until overridden |
| `lte update check` | Fetch the beta manifest and compare it. No pubkey or URL setup |
| `lte last` | Output of the last test, GPS or AT command |

## Version and beta updates

The LTE image is **MeshCore RAK LTE Repeater** `1.0.0-beta.1`, based on MeshCore v1.19.0. `FORK_VERSION` in `variants/rak4631/platformio.ini` is the semver. `FW_OTA_SEQ` (`git rev-list --count HEAD`) is the downgrade counter. The phone-app protocol level (`FIRMWARE_VER_LEVEL`) is unchanged.

`lte.ota.channel` is `beta` (default) or `stable`. Beta fetches:

`https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/beta/rak-lte.manifest`

That rolling prerelease tag holds only `rak-lte.manifest`. The manifest `url=` points at the image on an immutable tag such as `v1.0.0-beta.1` (`RAK4631_repeater_lte-1.0.0-beta.1.bin`). GitHub `releases/latest` is not used, because it skips prereleases. A future stable channel uses tag `stable` and `set lte.ota.channel stable`.

The built-in ed25519 public key is `2f25da45e0c184d1e6540f9386d87bfea9515612e05ba493276385072bbc9f47`. `get lte.ota.pubkey` prints `default ed25519 2f25da45...`. The signing seed stays offline and is not in this repo.

`lte.ota.auto` is `on` or `off` (default `off`). `lte.ota.check` is the hours between those checks (1..720, default 24). `get`/`set lte.ota.auto.hours` is the old name. An old `/lte.cfg` line `ota_auto_h` still loads.

A RAK4631 already running stock MeshCore repeater v1.19.x (or an older 1.1x image that still has `/com_prefs`) keeps its identity, name, passwords, radio settings, ACL, and regions when this firmware is flashed over USB DFU. LTE settings live only in `/lte.cfg`. Flashing back to stock leaves the identity in place and ignores `/lte.cfg`. Details are under "Upgrading from stock MeshCore" in [docs/rak-lte/README.md](docs/rak-lte/README.md).

The full preference table, command table, check-in JSON, location privacy rules, telemetry channel map, pin map and the release recipe are in [docs/rak-lte/README.md](docs/rak-lte/README.md).

## MeshCore Open Telemetry Profile

[MeshCore Open](https://github.com/zjs81/meshcore-open) can label telemetry readings with a telemetry profile. The profile for this firmware is [telemetry/mesh-utility.rak-lte-repeater.json](telemetry/mesh-utility.rak-lte-repeater.json) ([raw file](https://raw.githubusercontent.com/mesh-utility/MeshCore-RAK-LTE-Repeater/main/telemetry/mesh-utility.rak-lte-repeater.json)). Download it or copy its text into the app's telemetry profile settings.

It labels:

- **Repeater** (channel 1): battery voltage and MCU temperature.
- **LTE** (admin-only channels 110-115): LTE signal in dBm, modem state (Registered, Searching, No SIM, Error, ...), time since the last check-in, consecutive check-in failures, the legacy battery gate, and the exact GPS fix.
- **Environmental sensor**: a BME280 (temperature, humidity, pressure, altitude) found on channels 2-17.
- **Solar**: an INA219 current/voltage sensor such as the RAK16000 (bus voltage, current, power) found on channels 2-17.

The same file is also served by the [LTE Portal](https://lte-portal.mesh-utility.org/telemetry-profile.json) and the [web flasher](https://flasher.mesh-utility.org/telemetry/mesh-utility.rak-lte-repeater.json).

## Tests

Host-side tests need only a C++ compiler and Python, no hardware:

```
bash tools/rak-lte/test-gpsloc.sh
bash tools/rak-lte/test-ota-sign.sh
python3 tools/rak-lte/check-ota-ram.py .pio/build/RAK_4631_repeater_lte/firmware.elf   # after a build
```

OTA signing helpers are in `tools/rak-lte/`. Signing keys must never be committed (`keys/` and `*.key` are git-ignored).

## Credits and license

Based on [MeshCore](https://github.com/meshcore-dev/MeshCore) by the MeshCore developers (MIT license). The MIT license applies to this repo too, see [license.txt](license.txt).
